// PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
// Plain main-thread counters for the hover cascade. Printed once a second
// from Window::draw, then reset. No behaviour change anywhere.
module;

#include <cstdio>
#include <chrono>
#include <string>
#include <map>
#include <vector>
#include <algorithm>

export module Rev.Core.Probe;

export namespace Rev::Probe {

    inline constexpr bool enabled = false;

    enum class Site { StyleDiff, TextContent, TextMinContent, AnimatesLayout, ChildAdd, ChildRemove, ChildMove, Scroll, Resize, Count };

    inline const char* siteNames[] = { "style", "textContent", "textMin", "anim", "add", "remove", "move", "scroll", "resize" };

    struct Counters {
        long frames = 0;
        long dirty[int(Site::Count)] = {};
        long flex = 0;
        long measure = 0;
        long layout = 0;
        long glyphs = 0;
        long textBuilt = 0, textSkipped = 0;
        long refreshes = 0;
        long primsQueued = 0, primsWalked = 0;
        long boxBuilt = 0;
        long textLocal = 0;
        long pacedLate = 0, pacedOnTime = 0;
        long costMedianUs = 0, costP90Us = 0;
        std::map<std::string, long> dirtyBy;
        std::map<std::string, long> refreshBy;
        // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
        std::map<std::string, long> frameBy;
        long iconic = 0;
        long draws = 0, stencils = 0, clears = 0;
    };

    inline Counters counters;

    // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
    inline void frameRequested(const char* site) { if constexpr (!enabled) return; counters.frameBy[site]++; }
    inline void iconicFrame() { if constexpr (!enabled) return; counters.iconic++; }
    inline void drawCall() { if constexpr (!enabled) return; counters.draws++; }
    inline void stencilDraw() { if constexpr (!enabled) return; counters.stencils++; }
    inline void stencilClear() { if constexpr (!enabled) return; counters.clears++; }
    inline std::chrono::steady_clock::time_point lastPrint = std::chrono::steady_clock::now();

    // Refresh chain: the element that started it, and how deep we are.
    inline std::string refreshOrigin;
    inline int refreshDepth = 0;

    // The element's name, or its type when it carries only the default name.
    inline std::string label(const std::string& name, const char* type) {
        if (name.empty() || name == "Element") { return type; }
        return name;
    }

    inline void layoutDirty(Site site, const std::string& name, const char* type) {
        if constexpr (!enabled) return;
        counters.dirty[int(site)]++;
        if (site == Site::StyleDiff || site == Site::TextContent) {
            counters.dirtyBy[label(name, type)]++;
        }
    }

    inline void layoutDirty(Site site) { counters.dirty[int(site)]++; }

    inline void flexLayout() { counters.flex++; }
    inline void measureText() { counters.measure++; }
    inline void layoutText() { counters.layout++; }
    inline void glyphRebuild() { counters.glyphs++; }
    inline void textPrimitives(bool built) { if (built) { counters.textBuilt++; } else { counters.textSkipped++; } }

    inline void boxPrimitives() { counters.boxBuilt++; }
    inline void textLocal() { counters.textLocal++; }
    inline void primitivesPass(bool walked, long count) { if (walked) { counters.primsWalked += count; } else { counters.primsQueued += count; } }

    inline void refreshEnter(const std::string& name, const char* type) {
        if constexpr (!enabled) return;
        if (refreshDepth == 0) { refreshOrigin = label(name, type); }
        refreshDepth++;
    }

    inline void refreshLeave() { if constexpr (!enabled) return; refreshDepth--; }

    // The chain reached the window (a frame request).
    inline void refreshReached() {
        if constexpr (!enabled) return;
        counters.refreshes++;
        if (refreshDepth == 0) { counters.refreshBy["(window)"]++; }
        else { counters.refreshBy[refreshOrigin]++; }
    }

    // A paced frame was released: late = woke past its deadline.
    inline void paced(bool late, long medianUs, long p90Us) {
        if (late) { counters.pacedLate++; } else { counters.pacedOnTime++; }
        counters.costMedianUs = medianUs;
        counters.costP90Us = p90Us;
    }

    inline std::string top5(const std::map<std::string, long>& by) {
        std::vector<std::pair<std::string, long>> list(by.begin(), by.end());
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string out;
        for (size_t i = 0; i < list.size() && i < 5; i++) {
            out += " " + list[i].first + "=" + std::to_string(list[i].second);
        }
        return out;
    }

    // Count a frame; print and reset once a second.
    inline void frame() {
        if constexpr (!enabled) return;
        counters.frames++;
        auto now = std::chrono::steady_clock::now();
        if (now - lastPrint < std::chrono::seconds(1)) { return; }
        lastPrint = now;

        std::printf("[Probe] frames=%ld flex=%ld measure=%ld layoutText=%ld glyphs=%ld textPrims=%ld/%ld(built/skipped) refresh=%ld textLocal=%ld prims=%ld/%ld(queued/walked) dirty:",
            counters.frames, counters.flex, counters.measure, counters.layout, counters.glyphs,
            counters.textBuilt, counters.textSkipped, counters.refreshes, counters.textLocal,
            counters.primsQueued, counters.primsWalked);
        for (int i = 0; i < int(Site::Count); i++) {
            std::printf(" %s=%ld", siteNames[i], counters.dirty[i]);
        }
        std::printf(" paced=%ld/%ld(late/onTime) cost=%ld/%ldus(p50/p90)",
            counters.pacedLate, counters.pacedOnTime, counters.costMedianUs, counters.costP90Us);
        std::printf("\n[Probe] dirtyBy:%s | refreshBy:%s\n", top5(counters.dirtyBy).c_str(), top5(counters.refreshBy).c_str());
        // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
        double perFrame = counters.frames > 0 ? 1.0 / double(counters.frames) : 0.0;
        std::printf("[Probe] frameBy:%s | iconic=%ld | per frame: draws=%.1f stencils=%.1f clears=%.1f\n",
            top5(counters.frameBy).c_str(), counters.iconic,
            counters.draws * perFrame, counters.stencils * perFrame, counters.clears * perFrame);
        std::fflush(stdout);

        counters = Counters{};
    }
}
