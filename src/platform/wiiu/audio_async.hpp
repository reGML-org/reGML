#pragma once
#include "audio/sdl/audio.hpp"
#include <SDL2/SDL.h>
#include <deque>
#include <unordered_set>

namespace regml {
struct GameAudio::AsyncState {
    struct Task {
        int sound;
        std::filesystem::path path;
        const Package *package;
        std::size_t embedded_offset = 0, embedded_size = 0;
        bool has_embedded = false;
    };
    struct Completion {
        int sound;
        Clip *clip;
        std::string error;
    };

    AsyncState();
    ~AsyncState();
    bool pending(int sound) const;
    void finish(int sound);
    void post(Completion completion);
    void request(int sound,
                 std::filesystem::path path,
                 const Package &package,
                 std::size_t embedded_offset = 0,
                 std::size_t embedded_size = 0,
                 bool has_embedded = false);
    std::vector<Completion> take_completed();

  private:
    static int worker_entry(void *context);
    void worker_loop();
    mutable SDL_mutex *mutex_ = nullptr;
    SDL_cond *cond_ = nullptr;
    SDL_Thread *worker_ = nullptr;
    bool stopping_ = false;
    std::deque<Task> queue_;
    std::vector<Completion> completed_;
    std::unordered_set<int> pending_;
};
} // namespace regml
