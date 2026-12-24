#include "audio_async.hpp"
#include "error.hpp"
#include <fstream>

namespace regml {
GameAudio::AsyncState::AsyncState()
    : mutex_(SDL_CreateMutex()), cond_(SDL_CreateCond()) {
    if (!mutex_ || !cond_) {
        if (cond_) SDL_DestroyCond(cond_);
        if (mutex_) SDL_DestroyMutex(mutex_);
        throw Error(ErrorKind::io, "audio decode sync creation failed");
    }
    worker_ = SDL_CreateThread(worker_entry, "reGML audio decode", this);
    if (!worker_) {
        SDL_DestroyCond(cond_);
        SDL_DestroyMutex(mutex_);
        throw Error(ErrorKind::io, std::string("audio decoder thread: ") + SDL_GetError());
    }
}

GameAudio::AsyncState::~AsyncState() {
    SDL_LockMutex(mutex_);
    stopping_ = true;
    SDL_CondSignal(cond_);
    SDL_UnlockMutex(mutex_);
    if (worker_)
        SDL_WaitThread(worker_, nullptr);
    for (const auto &item : completed_)
        delete item.clip;
    SDL_DestroyCond(cond_);
    SDL_DestroyMutex(mutex_);
}

bool GameAudio::AsyncState::pending(int sound) const {
    SDL_LockMutex(mutex_);
    const bool result = pending_.contains(sound);
    SDL_UnlockMutex(mutex_);
    return result;
}

void GameAudio::AsyncState::finish(int sound) {
    SDL_LockMutex(mutex_);
    pending_.erase(sound);
    SDL_UnlockMutex(mutex_);
}

void GameAudio::AsyncState::post(Completion completion) {
    SDL_LockMutex(mutex_);
    completed_.push_back(std::move(completion));
    SDL_UnlockMutex(mutex_);
}

void GameAudio::AsyncState::request(int sound,
                                    std::filesystem::path path,
                                    const Package &package,
                                    std::size_t embedded_offset,
                                    std::size_t embedded_size,
                                    bool has_embedded) {
    SDL_LockMutex(mutex_);
    if (pending_.contains(sound)) {
        SDL_UnlockMutex(mutex_);
        return;
    }
    pending_.insert(sound);
    queue_.push_back(Task{sound, std::move(path), &package, embedded_offset, embedded_size, has_embedded});
    SDL_CondSignal(cond_);
    SDL_UnlockMutex(mutex_);
}

std::vector<GameAudio::AsyncState::Completion> GameAudio::AsyncState::take_completed() {
    std::vector<Completion> result;
    SDL_LockMutex(mutex_);
    result.swap(completed_);
    SDL_UnlockMutex(mutex_);
    return result;
}

int GameAudio::AsyncState::worker_entry(void *context) {
    static_cast<AsyncState *>(context)->worker_loop();
    return 0;
}

void GameAudio::AsyncState::worker_loop() {
    for (;;) {
        Task task{};
        SDL_LockMutex(mutex_);
        while (queue_.empty() && !stopping_)
            SDL_CondWait(cond_, mutex_);
        if (queue_.empty() && stopping_) {
            SDL_UnlockMutex(mutex_);
            return;
        }
        task = std::move(queue_.front());
        queue_.pop_front();
        SDL_UnlockMutex(mutex_);

        Clip *clip = nullptr;
        std::string error;
        try {
            std::vector<std::uint8_t> bytes;
            if (task.has_embedded) {
                bytes = task.package->read_bytes(task.embedded_offset, task.embedded_size);
            } else {
                std::ifstream file(task.path, std::ios::binary | std::ios::ate);
                if (!file)
                    throw Error(ErrorKind::io, "audio file missing: " + task.path.string());
                const auto size = file.tellg();
                if (size < 0 || size > 100'000'000)
                    throw Error(ErrorKind::unsupported, "audio file size exceeds limit");
                bytes.resize(static_cast<std::size_t>(size));
                file.seekg(0);
                file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!file)
                    throw Error(ErrorKind::io, "audio file read failed");
            }
            clip = decode(std::move(bytes)).release();
        } catch (const std::exception &exception) {
            error = exception.what();
        } catch (...) {
            error = "audio decode failed";
        }
        post({task.sound, clip, std::move(error)});
    }
}
} // namespace regml
