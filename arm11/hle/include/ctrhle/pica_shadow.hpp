// SPDX-License-Identifier: GPL-3.0-or-later
// A second GPU model that runs beside the first on the very same GX commands and is compared with it: the verification mode of a host backend against the
// software model on a real title (`3ds-run --gpu-compare`). The shadow reads guest memory like the first (textures, vertices) but writes its results to an
// overlay instead; after every display transfer the overlay holding the shadow's version of the LCD image is compared byte by byte with the memory the
// first model wrote, and then dropped. The title never sees the shadow.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ctrhle/gpu_backend.hpp"
#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

class GpuShadow {
public:
    // `real` is the guest's physical memory; `factory` makes the shadow's backend; `dump_dir` (may be empty) receives PNGs of the frames that differ most.
    GpuShadow(PhysicalMemory& real, const BackendFactoryFn& factory, std::function<void(const std::string&)> log, std::string dump_dir);
    ~GpuShadow();
    Gpu& gpu() { return *gpu_; }
    // The title issued a display transfer and both models did it: compare what each wrote.
    void compare(const DisplayTransfer& t);
    // One line: frames compared, bytes equal / within 2 / within 8 / beyond, the worst frame.
    std::string summary() const;

private:
    class Overlay;
    struct Totals {
        uint64_t frames = 0, bytes = 0, equal = 0, within2 = 0, within8 = 0, beyond = 0, frames_beyond = 0;
        uint64_t worst_frame = 0, worst_count = 0;
    } totals_;
    std::unique_ptr<Overlay> overlay_;
    std::unique_ptr<Gpu> gpu_;
    PhysicalMemory& real_;
    std::function<void(const std::string&)> log_;
    std::string dump_dir_;
    uint32_t dumped_ = 0;
};

}  // namespace ctrhle::pica
