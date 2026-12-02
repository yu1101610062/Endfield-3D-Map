#include "launch_cooldown.hpp"
#include <iostream>
int main() {
    try {
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        auto root = std::filesystem::path(temp) /
                    (L"EndfieldMapCoolDownTest-" + std::to_wstring(GetCurrentProcessId()));
        auto file = root / L"exit.bin";
        if (endfield_map::cooldown::remaining_ms(file))
            throw std::runtime_error("Missing stamp delayed startup");
        {
            endfield_map::cooldown::ExitStamp stamp(file);
            stamp.mark();
            auto delay = endfield_map::cooldown::remaining_ms(file, 1000);
            if (!delay || delay > 1000)
                throw std::runtime_error("Exit timestamp was not visible to the launcher");
            InterlockedExchange64(&stamp.record->exited, LONG64(endfield_map::cooldown::now() + 100000000));
            if (endfield_map::cooldown::remaining_ms(file))
                throw std::runtime_error("Future/corrupt stamp delayed startup");
        }
        std::filesystem::remove(file);
        std::filesystem::remove(root);
        std::cout << "Normal-exit cooldown and malformed timestamp handling passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
