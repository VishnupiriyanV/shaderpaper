// shaderpaper-battery on Windows: the same measurement as bin/shaderpaper-battery
// on Linux, in a console window to double-click.

#include <windows.h>

#include <powrprof.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

constexpr int kLeg = 60, kSettle = 20;

SYSTEM_BATTERY_STATE battery() {
    SYSTEM_BATTERY_STATE state{};
    CallNtPowerInformation(SystemBatteryState, nullptr, 0, &state, sizeof state);
    return state;
}

int service(const wchar_t *verb) {
    wchar_t self[32768], local[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    const std::wstring folder = std::wstring(self).substr(0, std::wstring(self).find_last_of(L'\\') + 1);
    std::wstring command =
        L"\"" + folder + L"shaderpaper-render.exe\" --service " + verb + L" \"" + local + L"\\shaderpaper\\active.json\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return -1;
    WaitForSingleObject(process.hProcess, 20000);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return int(code);
}

// The mean draw in watts over a leg, or -1 if the charger went in.
double measure() {
    Sleep(kSettle * 1000);
    double sum = 0;
    int count = 0;
    for (int i = 0; i < kLeg - kSettle; ++i) {
        const auto state = battery();
        if (!state.Discharging)
            return -1;
        // Milliwatts, negative while discharging.
        sum += std::abs(double(LONG(state.Rate))) / 1000;
        ++count;
        Sleep(1000);
    }
    return sum / count;
}

int run() {
    const auto state = battery();
    if (!state.BatteryPresent) {
        puts("No battery found.");
        return 1;
    }
    if (!state.Discharging) {
        puts("Unplug the charger first, then run this again.");
        return 1;
    }
    const bool was = service(L"is-active") == 0;
    puts("Show an empty desktop and leave the laptop alone for 4 minutes.");
    double off[2], on[2];
    int offs = 0, ons = 0, result = 0;
    for (const bool live : {false, true, true, false}) {
        if (service(live ? L"restart" : L"stop") != 0) {
            puts("Set a shader as wallpaper first, then run this again.");
            result = 1;
            break;
        }
        const double watts = measure();
        if (watts < 0) {
            puts("The charger was plugged in; stopping.");
            result = 1;
            break;
        }
        printf("  wallpaper %-3s  %.2f W\n", live ? "on" : "off", watts);
        (live ? on[ons++] : off[offs++]) = watts;
    }
    service(was ? L"restart" : L"stop");
    if (result)
        return result;
    const double without = (off[0] + off[1]) / 2, with = (on[0] + on[1]) / 2, extra = with - without;
    const double spread = std::max(std::abs(off[0] - off[1]), std::abs(on[0] - on[1]));
    printf("\nExtra power: %.2f W (legs of the same kind differed by up to %.2f W)\n", extra, spread);
    if (without > 0 && with > 0)
        printf("Full charge at this idle draw: %.1f h without, %.1f h with the wallpaper\n",
               state.MaxCapacity / 1000.0 / without, state.MaxCapacity / 1000.0 / with);
    if (spread > extra)
        puts("The difference is within the noise. Run it again with nothing else open.");
    return 0;
}

} // namespace

int main() {
    const int result = run();
    // A double-clicked console closes with the program, before anyone reads it.
    DWORD owners[2];
    if (GetConsoleProcessList(owners, 2) == 1) {
        puts("\nPress Enter to close.");
        getchar();
    }
    return result;
}
