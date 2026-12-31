#pragma once

#include <thread>

namespace dd1 {
class Dd1CoopRuntime;

class Dd1Overlay final {
public:
    void update(Dd1CoopRuntime& runtime, bool enabled) noexcept;
private:
    std::jthread worker_;
};
} // namespace dd1
