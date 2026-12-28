// Interactive Switchres backend test: A width height hz | U index | D index | X
// GPT-6.2

#include "../switchres.h"
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <vector>

static bool same_label(const modeline &a, const modeline &b)
{
    return a.width == b.width && a.height == b.height &&
           a.refresh == b.refresh && a.interlace == b.interlace;
}

static bool same_timings(const modeline &a, const modeline &b)
{
    return a.pclock == b.pclock && a.hactive == b.hactive &&
           a.hbegin == b.hbegin && a.hend == b.hend && a.htotal == b.htotal &&
           a.vactive == b.vactive && a.vbegin == b.vbegin &&
           a.vend == b.vend && a.vtotal == b.vtotal &&
           a.interlace == b.interlace && a.doublescan == b.doublescan &&
           a.hsync == b.hsync && a.vsync == b.vsync;
}

template <typename Modes>
static const modeline *find_label(const Modes &modes, const modeline &target)
{
    for (const auto &m : modes)
        if (same_label(m, target)) return &m;
    return nullptr;
}

template <typename Modes>
static const modeline *find_updated_mode(const Modes &modes, const modeline &candidate)
{
    for (const auto &mode : modes)
        if (mode.width == candidate.width && mode.height == candidate.height &&
            same_timings(mode, candidate))
            return &mode;
    return nullptr;
}

template <typename Modes>
static void show(const Modes &modes)
{
    std::printf("\n #   Resolution     Label  Actual Hz    Clock    Backend ID          Flags\n");
    for (size_t i = 0; i < modes.size(); ++i)
    {
        const auto &m = modes[i];
        std::printf("%2u   %4dx%-4d  @%3d  %9.4f  %8.3f   0x%016llx  0x%08x%s\n",
            unsigned(i + 1), m.width, m.height, m.refresh, m.vfreq,
            m.pclock / 1000000.0, (unsigned long long)m.platform_data,
            (unsigned)m.type, (m.type & MODE_DESKTOP) ? " desktop" : "");
    }
}

static display_manager *open_display(switchres_manager &manager, const char *screen)
{
    // Read the same INI settings on every fresh enumeration.
    manager.parse_config("switchres.ini");
    manager.set_option("display", screen);
    display_manager *display = manager.add_display(false);
    if (!display) return nullptr;
    display->parse_options();
    if (!display->init()) return nullptr;
    return display;
}

static void print_result(bool returned, bool observed)
{
    std::printf("Backend returned: %s\nObserved effect: %s\n",
        returned ? "SUCCESS" : "FAILURE", observed ? "YES" : "NO");
}

static bool generate_mode(
    display_manager *display,
    int width,
    int height,
    double refresh,
    modeline &mode)
{
    modeline source = {};
    modeline target = {};

    // Requested video mode
    source.hactive = width;
    source.vactive = height;
    source.vfreq = refresh;

    // New mode: fixed resolution and refresh,
    // but allow the generator to choose scan type.
    target = source;
    target.type = MODE_ADD | V_FREQ_EDITABLE | SCAN_EDITABLE;

    // Always use monitor range 0.
    target.range = 0;

    if (modeline_create(
            &source,
            &target,
            &display->range[0],
            &display->m_ds.gs) < 0 ||
        (target.result.weight & R_OUT_OF_RANGE))
    {
        return false;
    }

    // The generated timings determine the mode's
    // nominal resolution and refresh label.
    target.width = target.hactive;
    target.height = target.vactive;
    target.refresh = int(target.vfreq);

    // New mode, not associated with an existing backend entry.
    target.platform_data = 0;

    // Assign a unique internal ID.
    int max_id = 0;

    for (const auto &existing : display->video_modes)
        if (existing.id > max_id)
            max_id = existing.id;

    target.id = max_id + 1;

    mode = target;
    return true;
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "Usage: %s <display>\n", argv[0]);
        return 1;
    }

    for (;;)
    {
        switchres_manager manager;
        display_manager *display = open_display(manager, argv[1]);
        if (!display || !display->video())
        {
            std::fprintf(stderr, "Display/backend initialization failed\n");
            return 1;
        }
        std::printf("Screen: %s | Backend: %s | caps: 0x%x\n",
            argv[1], display->video()->api_name(), display->video()->caps());
        show(display->video_modes);

        char line[160] = {};
        std::printf("\nCommand (A width height hz | U index | D index | X): ");
        std::fflush(stdout);
        if (!std::fgets(line, sizeof(line), stdin)) break;
        char command = char(std::toupper((unsigned char)line[0]));
        if (command == 'X') break;

        modeline original = {};
        modeline candidate = {};
        bool returned = false;
        bool valid = false;
        bool is_add = false;
        bool is_update = false;

        if (command == 'A')
        {
            int width = 0, height = 0;
            float frequency = 0;
            if (std::sscanf(line + 1, "%d %d %f", &width, &height, &frequency) != 3 ||
                width <= 0 || height <= 0 || frequency <= 0)
            {
                std::puts("Usage: A width height frequency");
                continue;
            }
            if (!generate_mode(display, width, height, frequency, candidate))
            {
                std::puts("Modeline generation failed.");
                continue;
            }

            char modeline_text[256] = {};

            std::printf("Generated modeline: %s\n",
                modeline_print(&candidate, modeline_text, MS_FULL));

            // Insert the new mode into our internal table.
            display->video_modes.push_back(candidate);

            // Apply it through the backend.
            modeline *new_mode = &display->video_modes.back();

            is_add = true;
            valid = true;

            returned = display->add_mode(new_mode);
        }
        else if (command == 'U' || command == 'D')
        {
            int index = 0;
            char extra = 0;
            if (std::sscanf(line + 1, "%d %c", &index, &extra) != 1 ||
                index < 1 || index > int(display->video_modes.size()))
            {
                std::puts("Usage: U index | D index (from the table above)");
                continue;
            }
            modeline *selected = &display->video_modes[index - 1];
            original = *selected;
            candidate = original;
            valid = true;
            if (command == 'U')
            {
                candidate.htotal += 8;
                candidate.hfreq = double(candidate.pclock) / candidate.htotal;
                candidate.vfreq = candidate.hfreq / candidate.vtotal *
                    (candidate.interlace ? 2 : 1);
                // Never change width/height/refresh: they identify the mode.
                *selected = candidate;
                is_update = true;
                returned = display->update_mode(selected);
            }
            else
                returned = display->delete_mode(selected);
        }
        else
        {
            std::puts("Unknown command.");
            continue;
        }

        if (!valid) continue;
        // The test intentionally retains changes, rather than restoring them on
        // destruction; keep_changes is enabled ONLY on a manager that mutated modes.
        display->set_keep_changes(true);

        switchres_manager verifier;
        display_manager *fresh = open_display(verifier, argv[1]);
        if (!fresh)
        {
            std::puts("Verification enumeration failed.");
            continue;
        }
        const modeline *readback = is_update
            ? find_updated_mode(fresh->video_modes, candidate)
            : find_label(fresh->video_modes, is_add ? candidate : original);
        bool observed = is_update ? (readback != nullptr) :
                        is_add ? (readback && same_timings(*readback, candidate)) :
                                 !readback;
        print_result(returned, observed);
        if (is_update && readback)
        {
            std::printf("H total: original %d, requested %d, read back %d\n",
                original.htotal, candidate.htotal, readback->htotal);
            std::printf("Backend ID: original 0x%llx, read back 0x%llx\n",
                (unsigned long long)original.platform_data,
                (unsigned long long)readback->platform_data);
        }
    }
    return 0;
}
