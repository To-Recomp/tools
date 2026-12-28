// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/host.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "arm11/container.hpp"
#include "arm11host/audio.hpp"
#include "arm11host/frontend.hpp"
#include "ctrhle/png.hpp"
#ifdef ARM11_HAVE_SDL
#include "arm11host/window.hpp"
#include "ctrhle/pica_gl.hpp"
#endif
#include "kernel.hpp"

namespace arm11host {
namespace {

void usage() {
    std::fputs(
        "usage: 3ds-run <image> [--partition N] [--trace] [--lenient] [--timeout SECONDS] [--save-dir DIR] [--screenshot N FILE] [--window [SCALE]] [--wav FILE]\n"
        "  <image>      decrypted NCSD (.3ds, .cci) or NCCH (.cxi): the executable the code was generated from\n"
        "  --trace      log every SVC and every function entered (stderr)\n"
        "  --trace-ipc NAME  log every request and reply of the services whose name starts with NAME (e.g. fs:USER, APT)\n"
        "  --watch ADDR log every entry of the function at ADDR with r0-r3, sp and lr (repeatable; slows the run down)\n"
        "  --dump ADDR LEN FILE  at the end of the run write LEN guest bytes from ADDR to FILE (repeatable; debugging aid)\n"
        "  --lenient    log an unimplemented SVC and answer it with an error instead of stopping (discovery: see how far the title gets)\n"
        "  --timeout S  stop the process after S seconds (exit status 124)\n"
        "  --screenshot N FILE  N seconds after the start write both LCD framebuffers as FILE-top.png and FILE-bottom.png (repeatable)\n"
        "  --press KEY AT DURATION  hold a key (A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT) from AT seconds for DURATION seconds (repeatable)\n"
        "  --control FILE  (repeatable: one reader per file) live input: lines appended to FILE while the run goes (`press KEY DURATION`, `stick X Y DURATION`, `touch X Y DURATION` from now, `shot FILE` a window screenshot of the next frame, `play FILE` a relative script in frames, `clear` drops the inputs still to come, `speed X` changes the clock speed of --speed); `wait 600f` and `watch ADDR|*ADDR+OFF` logs each change of a guest word with its frame; `gate FILE WORD==VALUE ...` plays a frame script only while the conditions hold, `steer XWORD ZWORD TX TZ RADIUS TIMEOUT M0 M1 M2 M3 [quit] [WORD==VALUE ...]` walks the pad toward a point; `waitmem ADDR|*ADDR+OFF VALUE TIMEOUT [quit]` hold the file until the time or the guest word is reached (a milestone wait: with `quit` a timeout ends the run with status 4); for driving a title by hand or by a flow\n"
        "  --script FILE  input script: lines `press KEY AT DURATION`, `stick X Y AT DURATION`, `touch X Y AT DURATION`, each optionally `every PERIOD until END`; times in seconds or frames (300f = the title's 300th GX display transfer); `#` comments (repeatable, merged with the options above)\n"
        "  --stick X Y AT DURATION  hold the circle pad at X Y (-156..156, y up) from AT seconds for DURATION seconds (repeatable)\n"
        "  --touch X Y AT DURATION  touch the bottom screen at pixel X Y (0..319, 0..239) from AT seconds for DURATION seconds (repeatable)\n"
        "  --window [SCALE]     show both screens in a window (SDL3, if built with it) and take keyboard, game controller and mouse input (see arm11host/window.hpp); SCALE sizes it (default 2)\n"
        "  --wav FILE           write the DSP's final mix (16-bit stereo, 32728 Hz) to FILE as a WAV file\n"
        "  --dump-aac FILE      append the ADTS data of every AAC decode request on the DSP binary pipe to FILE (debugging aid)\n"
        "  --audio              play the DSP's final mix through the default audio device (SDL3; implied by --window, --mute turns it off)\n"
        "  --log-speed          once per second print `[speed] guest S s: F fps, X x real time, P pictures shown` (stderr; P is 0 while the title draws nothing: a hang)\n"
        "  --mute               no audio device, even with --window\n"
        "  --speed X            run the display and audio clocks X times faster than the console (up to 16; a fast-forward for scripted test runs, frame-timed scripts replay the same, audio is out of pace: use --mute)\n"
        "  --gpu-draws AT N     AT seconds after the start log the next N GPU draws in detail (target, viewport, state, first vertices; debugging aid; repeatable)\n"
        "  --trap-invalid AT N  from AT seconds on log the next N invalid VFP operations (a NaN made from numbers: 0/0, 0*inf, inf-inf, sqrt(-x)) with the thread, operands and guest call chain (debugging aid)\n"
        "  --gpu auto|software|gl  the GPU backend: auto (default: gl when there is a --window and an OpenGL 3.3 context can be made, else software; logged once), software (the reference model) or gl (OpenGL 3.3 core through SDL3: the PICA200 on the host GPU, see ADR 0006; with --window it draws into the window, else into a hidden one; no context is an error)\n"
        "  --gpu-compare DIR    verification mode: the software model draws as usual and the OpenGL backend (hidden window) draws every command beside it; after each display transfer the two LCD images are compared and the totals logged at the end (frames that differ most go to DIR as PNGs; `-`: none)\n"
        "  --window-screenshot N FILE  with --window, N seconds (or `300f`: frames, GX display transfers) after the start write what the window shows (both screens as laid out in it) as FILE (PNG; repeatable)\n"
        "  --gpu-threads N      worker threads of the GPU model besides the calling one (default: the host's cores up to 8, less one; 0 = single thread; the image does not depend on it)\n"
        "  --gpu-dump-dir DIR   with --gpu-draws, also save the render target as DIR/draw-NNNNNN.png after every logged draw that wrote pixels\n"
        "  --peek ADDR N        with every screenshot (and at the end) log N guest words from ADDR; *ADDR+OFF reads from the pointer stored at ADDR (debugging aid; repeatable)\n"
        "  --parallel   run guest threads truly in parallel (default: one at a time on the one application core, switching when a thread blocks or is preempted)\n"
        "  --save-dir D host directory of the title's save-data archive (created on demand; without it the archive does not exist)\n"
        "exit status: svcExitProcess code; 124 timeout; 70 guest fault; 71 err:f ThrowFatalError; 2 usage or load error\n",
        stderr);
}

}  // namespace

int run(int argc, char** argv, const arm11rt::Program& program) {
    std::string image;
    int partition = -1;
    bool trace = false, lenient = false, parallel = false;
    std::string save_dir, trace_ipc;
    std::vector<uint32_t> watch;
    struct Dump {
        uint32_t addr, len;
        std::string file;
    };
    std::vector<Dump> dumps;
    double timeout = 0, speed = 1.0;
    std::vector<std::pair<double, std::string>> shots;
    struct Peek {
        uint32_t addr, words, offset;
        bool deref;
    };
    std::vector<Peek> peeks;
    std::vector<std::pair<double, uint32_t>> draw_logs;
    static std::atomic<int> trap_invalid{0};
    std::vector<std::pair<double, int>> trap_logs;
    std::string gpu_dump_dir;
    int gpu_threads = -1;
    InputScript script;
    std::vector<std::string> control_paths;
    bool use_window = false, want_audio = false, mute = false, log_speed = false;
    std::string wav_path, aac_dump_path;
    int window_scale = 2;
    GpuMode gpu_mode = GpuMode::Auto;
    bool gpu_gl = false, gpu_compare = false;
    std::string gpu_compare_dir;
    struct WindowShot {
        double at;
        bool frames;  // `at` counts GX display transfers (12f), not seconds
        std::string file;
        bool operator<(const WindowShot& o) const { return std::tie(frames, at) < std::tie(o.frames, o.at); }
    };
    std::vector<WindowShot> window_shots;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--trace") trace = true;
        else if (a == "--lenient") lenient = true;
        else if (a == "--parallel") parallel = true;
        else if (a == "--save-dir" && i + 1 < argc) save_dir = argv[++i];
        else if (a == "--trace-ipc" && i + 1 < argc) trace_ipc = argv[++i];
        else if (a == "--watch" && i + 1 < argc) watch.push_back(uint32_t(std::strtoul(argv[++i], nullptr, 0)));
        else if (a == "--partition" && i + 1 < argc) partition = std::atoi(argv[++i]);
        else if (a == "--dump" && i + 3 < argc) {
            dumps.push_back({uint32_t(std::strtoul(argv[i + 1], nullptr, 0)), uint32_t(std::strtoul(argv[i + 2], nullptr, 0)), argv[i + 3]});
            i += 3;
        } else if (a == "--peek" && i + 2 < argc) {
            const char* t = argv[i + 1];
            const bool deref = *t == '*';  // *ADDR+OFF: the words at (the word at ADDR) + OFF
            char* end = nullptr;
            const uint32_t addr = uint32_t(std::strtoul(deref ? t + 1 : t, &end, 0));
            const uint32_t off = deref && *end == '+' ? uint32_t(std::strtoul(end + 1, nullptr, 0)) : 0;
            peeks.push_back(Peek{addr, uint32_t(std::atoi(argv[i + 2])), off, deref});
            i += 2;
        } else if (a == "--press" && i + 3 < argc) {
            const uint32_t bit = ctrhle::key_bit(argv[i + 1]);
            if (!bit) {
                std::fprintf(stderr, "3ds-run: unknown key %s\n", argv[i + 1]);
                return 2;
            }
            script.add_key(bit, std::atof(argv[i + 2]), std::atof(argv[i + 3]));
            i += 3;
        } else if (a == "--control" && i + 1 < argc) {
            control_paths.push_back(argv[++i]);
        } else if (a == "--script" && i + 1 < argc) {
            std::ifstream f(argv[i + 1]);
            if (!f) {
                std::fprintf(stderr, "3ds-run: cannot read the script %s\n", argv[i + 1]);
                return 2;
            }
            std::stringstream text;
            text << f.rdbuf();
            std::string why;
            if (!script.parse(text.str(), why)) {
                std::fprintf(stderr, "3ds-run: %s: %s\n", argv[i + 1], why.c_str());
                return 2;
            }
            i++;
        } else if (a == "--stick" && i + 4 < argc) {
            script.add_stick(std::atoi(argv[i + 1]), std::atoi(argv[i + 2]), std::atof(argv[i + 3]), std::atof(argv[i + 4]));
            i += 4;
        } else if (a == "--touch" && i + 4 < argc) {
            script.add_touch(std::atoi(argv[i + 1]), std::atoi(argv[i + 2]), std::atof(argv[i + 3]), std::atof(argv[i + 4]));
            i += 4;
        } else if (a == "--wav" && i + 1 < argc) {
            wav_path = argv[++i];
        } else if (a == "--dump-aac" && i + 1 < argc) {
            aac_dump_path = argv[++i];
        } else if (a == "--audio") {
            want_audio = true;
        } else if (a == "--speed" && i + 1 < argc) {
            speed = std::atof(argv[++i]);
            if (!(speed > 0 && speed <= 16)) {
                std::fprintf(stderr, "3ds-run: --speed takes a factor above 0 and up to 16\n");
                return 2;
            }
        } else if (a == "--log-speed") {
            log_speed = true;
        } else if (a == "--mute") {
            mute = true;
        } else if (a == "--window") {
            use_window = true;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') window_scale = std::atoi(argv[++i]);
        } else if (a == "--trap-invalid" && i + 2 < argc) {
            trap_logs.emplace_back(std::atof(argv[i + 1]), std::atoi(argv[i + 2]));
            i += 2;
        } else if (a == "--gpu-compare" && i + 1 < argc) {
            gpu_compare = true;
            gpu_compare_dir = argv[++i] == std::string("-") ? "" : argv[i];
        } else if (a == "--window-screenshot" && i + 2 < argc) {
            double at = 0;
            bool in_frames = false;
            if (!parse_when(argv[i + 1], at, in_frames)) {
                std::fprintf(stderr, "3ds-run: --window-screenshot: %s is not a time (seconds, or frames like 300f)\n", argv[i + 1]);
                return 2;
            }
            window_shots.push_back({at, in_frames, argv[i + 2]});
            i += 2;
        } else if (a == "--gpu" && i + 1 < argc) {
            if (!parse_gpu_mode(argv[++i], gpu_mode)) {
                usage();
                return 2;
            }
        } else if (a == "--gpu-threads" && i + 1 < argc) {
            gpu_threads = std::atoi(argv[++i]);
        } else if (a == "--gpu-dump-dir" && i + 1 < argc) {
            gpu_dump_dir = argv[++i];
        } else if (a == "--gpu-draws" && i + 2 < argc) {
            draw_logs.emplace_back(std::atof(argv[i + 1]), uint32_t(std::atoi(argv[i + 2])));
            i += 2;
        } else if (a == "--screenshot" && i + 2 < argc) {
            shots.emplace_back(std::atof(argv[i + 1]), argv[i + 2]);
            i += 2;
        } else if (a == "--timeout" && i + 1 < argc) timeout = std::atof(argv[++i]);
        else if (!a.empty() && a[0] != '-' && image.empty()) image = a;
        else {
            usage();
            return 2;
        }
    }
    if (image.empty()) {
        usage();
        return 2;
    }

#ifdef ARM11_HAVE_SDL
    const bool have_sdl = true;
#else
    const bool have_sdl = false;
#endif
    if (gpu_compare && gpu_mode == GpuMode::Auto) gpu_mode = GpuMode::Software;  // the shadow is the OpenGL one: the reference draws
    const GpuPlan gpu_plan = plan_gpu(gpu_mode, use_window, have_sdl);
    gpu_gl = gpu_plan.try_gl;
    std::string software_reason = gpu_plan.software_reason;  // why `--gpu auto` ended on the software model (logged once)

    arm11::Executable exe;
    std::shared_ptr<const arm11::Source> source;
    try {
        source = std::make_shared<arm11::FileSource>(image);
        exe = arm11::load_executable(*source, partition);
    } catch (const arm11::Error& e) {
        std::fprintf(stderr, "3ds-run: %s\n", e.what());
        return 2;
    }
    if (program.has_hash && std::memcmp(program.code_sha256, exe.code_sha256.data(), 32) != 0) {
        std::fprintf(stderr, "3ds-run: this build was generated from another executable (.code SHA-256 %s, expected %s); run arm11-gen on this image\n",
                     arm11::to_hex(exe.code_sha256).c_str(), [&] {
                         arm11::Sha256Digest d;
                         std::memcpy(d.data(), program.code_sha256, 32);
                         return arm11::to_hex(d);
                     }().c_str());
        return 2;
    }
    if (exe.image.entry != program.entry) {
        std::fprintf(stderr, "3ds-run: entry point 0x%08x differs from the generated one 0x%08x\n", exe.image.entry, program.entry);
        return 2;
    }

    static arm11rt::System sys;  // never destroyed: the process ends with _Exit
    sys.trace = trace;
    sys.watch = watch;
    sys.load_program(program);
    if (!trap_logs.empty()) {
        static arm11rt::System* trap_sys = &sys;
        arm11rt::invalid_op_hook = [](arm11rt::Cpu& c, double x, double y) {
            if (trap_invalid.fetch_sub(1) <= 0) return;
            std::lock_guard<std::mutex> g(trap_sys->log_mu);
            std::fprintf(stderr, "3ds-run: invalid VFP operation on %g and %g in thread %u (pc 0x%08x if tracked; lr 0x%08x)%s\n", x, y, c.thread_id, c.pc, c.r[14],
                         arm11rt::guest_backtrace(c).c_str());
        };
    }
    Options opt;
    static std::string gl_error;  // why the OpenGL backend could not be made
#ifdef ARM11_HAVE_SDL
    // the window of the OpenGL backend exists before the GPU does
    static std::unique_ptr<Window> win;
    if (gpu_gl) {
        ctrhle::pica::GlBackendConfig gc;
        if (use_window) {
            std::string werr;
            win = Window::create(window_scale, "3ds-run", werr, true);
            if (!win && gpu_mode == GpuMode::Gl) {
                std::fprintf(stderr, "3ds-run: window: %s\n", werr.c_str());
                return 2;
            }
            if (!win) {  // auto: a window for the software model is made below
                gpu_gl = false;
                software_reason = "no OpenGL window: " + werr;
            } else {
                gc.sdl_window = win->native_window();
            }
        }
        if (gpu_gl) opt.gpu_backend = ctrhle::pica::gl_backend_factory(gc, [](const std::string& e) { gl_error = e; });
    }
    if (gpu_compare) {
        opt.gpu_shadow = ctrhle::pica::gl_backend_factory(ctrhle::pica::GlBackendConfig{}, [](const std::string& e) { std::fprintf(stderr, "3ds-run: --gpu-compare: %s\n", e.c_str()); });
        opt.gpu_shadow_dir = gpu_compare_dir;
    }
#else
    if (gpu_gl || gpu_compare) {
        std::fprintf(stderr, "3ds-run: this build has no OpenGL backend (SDL3 was not found when it was configured)\n");
        return 2;
    }
#endif
    opt.lenient = lenient;
    opt.parallel = parallel;
    opt.speed = speed;
    opt.save_dir = save_dir;
    opt.trace_ipc = trace_ipc;
    static Kernel kernel(sys, exe, program, source, opt);
    std::string err;
    if (!kernel.setup_process(err)) {
        std::fprintf(stderr, "3ds-run: %s\n", err.c_str());
        return 2;
    }
    if (gpu_gl && std::strcmp(kernel.gpu_backend_name(), "gl") != 0) {
        if (gpu_mode == GpuMode::Gl) {
            std::fprintf(stderr, "3ds-run: --gpu gl: no OpenGL 3.3 core context (%s)\n", gl_error.c_str());
            return 2;
        }
        // auto: the model went on with the software renderer; the window made for OpenGL cannot show it, so it is made again without
        gpu_gl = false;
        software_reason = "no OpenGL 3.3 core context (" + gl_error + ")";
#ifdef ARM11_HAVE_SDL
        win.reset();
#endif
    }
    if (gpu_mode == GpuMode::Auto) {
        if (gpu_gl) std::fprintf(stderr, "3ds-run: --gpu auto: using the OpenGL backend\n");
        else std::fprintf(stderr, "3ds-run: --gpu auto: using the software renderer: %s\n", software_reason.c_str());
    }
    if (!gpu_dump_dir.empty()) kernel.set_gpu_dump_dir(gpu_dump_dir);
    if (!aac_dump_path.empty()) {
        static FILE* aac_dump = std::fopen(aac_dump_path.c_str(), "ab");
        if (!aac_dump) {
            std::fprintf(stderr, "3ds-run: cannot open %s\n", aac_dump_path.c_str());
            return 2;
        }
        kernel.set_aac_tap([](const uint8_t* d, uint32_t n) {
            std::fwrite(d, 1, n, aac_dump);
            std::fflush(aac_dump);
        });
    }
    if (gpu_threads >= 0) kernel.set_gpu_threads(unsigned(gpu_threads));
    // the audio outputs: a WAV file and/or the audio device (kept for the life of the process, which ends with _Exit)
    static std::unique_ptr<WavWriter> wav;
    if (!wav_path.empty()) {
        std::string werr;
        wav = WavWriter::create(wav_path, werr);
        if (!wav) {
            std::fprintf(stderr, "3ds-run: %s\n", werr.c_str());
            return 2;
        }
    }
#ifdef ARM11_HAVE_SDL
    static std::unique_ptr<SdlAudio> speaker;
    if ((want_audio || use_window) && !mute) {
        std::string aerr;
        speaker = SdlAudio::create(aerr);
        if (!speaker) std::fprintf(stderr, "3ds-run: no audio device (%s): continuing without sound\n", aerr.c_str());
        else std::fprintf(stderr, "3ds-run: audio: %s\n", speaker->describe().c_str());
    }
    if (wav || speaker)
        kernel.set_audio_sink([](const int16_t* s, uint32_t n) {
            if (wav) wav->push(s, n);
            if (speaker) speaker->push(s, n);
        });
#else
    if (want_audio) std::fprintf(stderr, "3ds-run: this build has no audio device (SDL3 was not found when it was configured); --wav still works\n");
    if (wav) kernel.set_audio_sink([](const int16_t* s, uint32_t n) { wav->push(s, n); });
#endif
    kernel.start_main();
    if (log_speed)
        std::thread([] {
            auto last = std::chrono::steady_clock::now();
            uint64_t v0 = 0, t0 = 0;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const auto now = std::chrono::steady_clock::now();
                const uint64_t v = kernel.vblanks(), t = kernel.display_transfers();
                std::fprintf(stderr, "3ds-run: %s\n", speed_line(v, v - v0, t - t0, std::chrono::duration<double>(now - last).count()).c_str());
                last = now, v0 = v, t0 = t;
            }
        }).detach();
    // input sources: 0 the command line script, 1 the window
    static ctrhle::InputMixer mixer([](const ctrhle::Input& in) { kernel.set_input(in); });
    if (!script.empty()) {
        std::thread([&script] {
            const auto t0 = std::chrono::steady_clock::now();
            ctrhle::Input last;
            const double end = script.end();
            const uint64_t end_frames = script.end_frames();
            for (;;) {
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const uint64_t frames = kernel.display_transfers();
                const ctrhle::Input in = script.at(t, frames);
                if (in != last) mixer.set(0, in);
                last = in;
                if (t >= end && frames >= end_frames) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }).detach();
    }
    // live input: a file read as it grows (source 2 of the mixer); `shot` lines are served by the window loop
    static std::mutex ctl_mu;
    static InputScript ctl_script;
    static std::deque<std::string> ctl_shots;
    // gates: scripts whose clock (frames) runs only while their conditions hold; each one is a source of the mixer
    struct Gate {
        GatedScript script;
        std::vector<GateCond> conds;
        int source = 0;
    };
    static std::vector<Gate> gates;
    static int gate_sources = 0;
    static std::atomic<bool> quit_requested{false}, wait_failed{false};
    if (!control_paths.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto now = [t0] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        // one reader per file: a file held by a wait does not stop the others (a second file answers `shot`, `peek` and `quit` while a flow waits)
        for (const auto& control_path : control_paths) std::thread([control_path, now] {
            std::ifstream in(control_path);
            std::string line;
            for (;;) {
                while (std::getline(in, line)) {
                    ControlCommand cmd;
                    std::string cerr;
                    if (!parse_control_line(line, now(), kernel.display_transfers(), cmd, cerr)) {
                        std::fprintf(stderr, "3ds-run: --control: %s: %s\n", line.c_str(), cerr.c_str());
                        continue;
                    }
                    // waits hold this reader only (not ctl_mu: the inputs already started keep playing)
                    if (cmd.kind == ControlCommand::Kind::Wait || cmd.kind == ControlCommand::Kind::WaitMem) {
                        const bool frames = cmd.timeout_frames;
                        const uint64_t f0 = kernel.display_transfers();
                        const double s0 = now();
                        const auto elapsed = [&] { return frames ? double(kernel.display_transfers() - f0) : now() - s0; };
                        const auto poll = [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
                        if (cmd.kind == ControlCommand::Kind::Wait) {
                            while (elapsed() < cmd.timeout) poll();
                            continue;
                        }
                        const auto read = [](uint32_t a, uint32_t& v) { return kernel.read_word(a, v); };
                        if (wait_for_word(cmd.ref, cmd.value, cmd.timeout, read, elapsed, poll)) {
                            std::fprintf(stderr, "3ds-run: control: %s reached after %.0f %s (frame %llu)\n", line.c_str(), elapsed(), frames ? "frames" : "s",
                                         (unsigned long long)kernel.display_transfers());
                        } else {
                            uint32_t v = 0;
                            const bool have = read_word_ref(cmd.ref, read, v);
                            std::fprintf(stderr, "3ds-run: control: waitmem TIMEOUT after %.0f %s (frame %llu): %s (the word is %s0x%08x)\n", elapsed(), frames ? "frames" : "s",
                                         (unsigned long long)kernel.display_transfers(), line.c_str(), have ? "" : "unreadable, last ", have ? v : 0u);
                            if (cmd.quit_on_timeout) wait_failed = true, quit_requested = true;
                        }
                        continue;
                    }
                    if (cmd.kind == ControlCommand::Kind::Steer) {
                        const bool frames = cmd.timeout_frames;
                        const uint64_t f0 = kernel.display_transfers();
                        const double s0 = now();
                        const auto read = [](uint32_t a, uint32_t& v) { return kernel.read_word(a, v); };
                        bool arrived = false;
                        float x = 0, z = 0;
                        bool left = false;
                        Sidestep sidestep;
                        uint64_t paused = 0, last = kernel.display_transfers();  // frames spent held (a fight, a menu) do not count against the timeout
                        const auto spent = [&] { return frames ? double(kernel.display_transfers() - f0 - paused) : now() - s0; };
                        while (spent() < cmd.timeout) {
                            if (!gate_open(cmd.gate, read)) {  // the place of this waypoint is gone
                                left = true;
                                break;
                            }
                            const uint64_t at = kernel.display_transfers();
                            if (!gate_open(cmd.hold, read)) {
                                if (frames) paused += at - last;
                                last = at;
                                mixer.set(8, ctrhle::Input());
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                continue;
                            }
                            last = at;
                            uint32_t wx = 0, wz = 0;
                            if (read_word_ref(cmd.ref, read, wx) && read_word_ref(cmd.ref2, read, wz)) {
                                std::memcpy(&x, &wx, 4);
                                std::memcpy(&z, &wz, 4);
                                if (std::hypot(cmd.tx - x, cmd.tz - z) <= cmd.radius) {
                                    arrived = true;
                                    break;
                                }
                                sidestep.update(at, x, z);
                                float tx = 0, tz = 0;
                                sidestep.aim(at, x, z, cmd.tx, cmd.tz, tx, tz);
                                int px = 0, py = 0;
                                steer_pad(x, z, tx, tz, cmd.pad, px, py);
                                ctrhle::Input in;
                                in.circle_x = int16_t(px), in.circle_y = int16_t(py);
                                mixer.set(8, in);
                            }
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                        mixer.set(8, ctrhle::Input());
                        if (left) continue;  // skipped without a word: a route whose map has changed passes its lines at once
                        std::fprintf(stderr, "3ds-run: control: %s %s at (%.1f, %.1f) after %.0f %s (frame %llu): %s\n", arrived ? "steer arrived" : "steer TIMEOUT", arrived ? "" : "still",
                                     x, z, spent(), frames ? "frames" : "s", (unsigned long long)kernel.display_transfers(), line.c_str());
                        if (!arrived && cmd.quit_on_timeout) wait_failed = true, quit_requested = true;
                        continue;
                    }
                    if (cmd.kind == ControlCommand::Kind::Watch) {
                        std::thread([ref = cmd.ref] {
                            uint32_t last = 0;
                            bool have = false;
                            const auto read = [](uint32_t a, uint32_t& v) { return kernel.read_word(a, v); };
                            for (;;) {
                                uint32_t v = 0;
                                if (read_word_ref(ref, read, v) && (!have || v != last)) {
                                    char name[48];
                                    std::snprintf(name, sizeof name, ref.deref ? "*0x%x+0x%x" : "0x%x", ref.addr, ref.offset);
                                    std::fprintf(stderr, "3ds-run: watch %s: %s0x%08x at frame %llu\n", name, have ? "" : "first ", v, (unsigned long long)kernel.display_transfers());
                                    last = v, have = true;
                                }
                                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                            }
                        }).detach();
                        continue;
                    }
                    std::lock_guard<std::mutex> g(ctl_mu);
                    if (cmd.kind == ControlCommand::Kind::Input) {
                        ctl_script.parse(cmd.script_text, cerr);
                        std::fprintf(stderr, "3ds-run: control: %s\n", cmd.script_text.c_str());
                    }
                    else if (cmd.kind == ControlCommand::Kind::Shot) ctl_shots.push_back(cmd.file);
                    else if (cmd.kind == ControlCommand::Kind::Play) {
                        std::ifstream f(cmd.file);
                        std::stringstream body;
                        body << f.rdbuf();
                        std::string shifted;
                        if (!f) std::fprintf(stderr, "3ds-run: --control: cannot read %s\n", cmd.file.c_str());
                        else if (!shift_script_frames(body.str(), kernel.display_transfers() + 3, shifted, cerr) || !ctl_script.parse(shifted, cerr))
                            std::fprintf(stderr, "3ds-run: --control: play %s: %s\n", cmd.file.c_str(), cerr.c_str());
                        else std::fprintf(stderr, "3ds-run: control: play %s from frame %llu\n", cmd.file.c_str(), (unsigned long long)(kernel.display_transfers() + 3));
                    }
                    else if (cmd.kind == ControlCommand::Kind::Gate) {
                        std::ifstream f(cmd.file);
                        std::stringstream body;
                        body << f.rdbuf();
                        std::string unshifted;
                        InputScript parsed;
                        if (!f) std::fprintf(stderr, "3ds-run: --control: cannot read %s\n", cmd.file.c_str());
                        else if (!shift_script_frames(body.str(), 0, unshifted, cerr) || !parsed.parse(unshifted, cerr))
                            std::fprintf(stderr, "3ds-run: --control: gate %s: %s\n", cmd.file.c_str(), cerr.c_str());
                        else {
                            gates.push_back({GatedScript(std::move(parsed), kernel.display_transfers()), cmd.gate, 16 + gate_sources++});
                            std::fprintf(stderr, "3ds-run: control: gate %s (%zu conditions) from frame %llu\n", cmd.file.c_str(), cmd.gate.size(), (unsigned long long)kernel.display_transfers());
                        }
                    }
                    else if (cmd.kind == ControlCommand::Kind::Clear) {
                        ctl_script = InputScript();
                        for (const Gate& g : gates) mixer.set(g.source, ctrhle::Input());
                        gates.clear();
                    }
                    else if (cmd.kind == ControlCommand::Kind::Speed) kernel.set_speed(cmd.speed), std::fprintf(stderr, "3ds-run: control: speed %g\n", cmd.speed);
                    else if (cmd.kind == ControlCommand::Kind::Peek) kernel.peek(cmd.ref.addr, cmd.count, cmd.ref.deref, cmd.ref.offset);
                    else if (cmd.kind == ControlCommand::Kind::Poke) kernel.poke(cmd.addr, cmd.value);
                    else if (cmd.kind == ControlCommand::Kind::Dump) kernel.dump(cmd.addr, cmd.count, cmd.file);
                    else if (cmd.kind == ControlCommand::Kind::Stats) {
                        kernel.log_service_summary();
#ifdef ARM11_HAVE_SDL
                        if (speaker) std::fprintf(stderr, "3ds-run: %s\n", speaker->stats().c_str());
#endif
                    }
                    else if (cmd.kind == ControlCommand::Kind::Quit) quit_requested = true;
                }
                in.clear();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }).detach();
        std::thread([t0] {
            ctrhle::Input last;
            for (;;) {
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                ctrhle::Input cur;
                {
                    std::lock_guard<std::mutex> lock(ctl_mu);
                    const uint64_t frames = kernel.display_transfers();
                    cur = ctl_script.at(t, frames);
                    for (Gate& g : gates)
                        mixer.set(g.source, g.script.step(frames, gate_open(g.conds, [](uint32_t a, uint32_t& w) { return kernel.read_word(a, w); })));
                }
                if (cur != last) mixer.set(2, cur);
                last = cur;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }).detach();
    }
    std::thread shooter;
    if (!shots.empty() || !peeks.empty()) {
        if (shots.empty()) shots.emplace_back(5.0, "");
        std::sort(shots.begin(), shots.end());
        shooter = std::thread([&shots, &peeks] {
            const auto t0 = std::chrono::steady_clock::now();
            for (const auto& s : shots) {
                std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(s.first)));
                if (!s.second.empty()) kernel.screenshot(s.second);
                for (const auto& p : peeks) kernel.peek(p.addr, p.words, p.deref, p.offset);
            }
        });
        shooter.detach();
    }
    if (!trap_logs.empty()) {
        std::sort(trap_logs.begin(), trap_logs.end());
        std::thread([&trap_logs] {
            const auto t0 = std::chrono::steady_clock::now();
            for (const auto& d : trap_logs) {
                std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(d.first)));
                trap_invalid.store(d.second);
            }
        }).detach();
    }
    if (!draw_logs.empty()) {
        std::sort(draw_logs.begin(), draw_logs.end());
        std::thread([&draw_logs] {
            const auto t0 = std::chrono::steady_clock::now();
            for (const auto& d : draw_logs) {
                std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(d.first)));
                kernel.log_draws(d.second);
            }
        }).detach();
    }
    int code = 0;
    if (use_window) {
#ifdef ARM11_HAVE_SDL
        if (!win) {
            std::string werr;
            win = Window::create(window_scale, "3ds-run", werr);
            if (!win) {
                std::fprintf(stderr, "3ds-run: window: %s\n", werr.c_str());
                return 2;
            }
        }
        std::atomic<bool> finished{false};
        std::atomic<int> result{0};
        std::thread([&] {
            result = kernel.wait(timeout);
            finished = true;
        }).detach();
        ctrhle::pica::Image top, bottom, shot;
        std::sort(window_shots.begin(), window_shots.end());
        size_t next_shot = 0;
        const auto t_start = std::chrono::steady_clock::now();
        auto next = std::chrono::steady_clock::now();
        while (!finished) {
            std::string ctl_file;
            {
                std::lock_guard<std::mutex> g(ctl_mu);
                if (!ctl_shots.empty()) {
                    ctl_file = ctl_shots.front();
                    ctl_shots.pop_front();
                }
            }
            const double now_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
            const uint64_t now_frames = kernel.display_transfers();
            // seconds first, then frames, each sorted: a shot of the other unit does not wait behind this one
            size_t due = window_shots.size();
            for (size_t k = next_shot; k < window_shots.size(); k++)
                if (window_shots[k].frames ? double(now_frames) >= window_shots[k].at : now_s >= window_shots[k].at) {
                    due = k;
                    break;
                }
            const bool timed_shot = due < window_shots.size();
            const bool want_shot = timed_shot || !ctl_file.empty();
            if (!win->pump() || quit_requested) break;
            mixer.set(1, win->input());
            if (win->uses_opengl()) {
                float ww, wh;
                win->size(ww, wh);
                const ScreenLayout l = win->layout();
                const ctrhle::pica::PresentRect rects[2] = {{l.top.x, l.top.y, l.top.w, l.top.h}, {l.bottom.x, l.bottom.y, l.bottom.w, l.bottom.h}};
                kernel.present_screens(rects, uint32_t(ww), uint32_t(wh), want_shot ? &shot : nullptr);
            } else {
                const bool have_top = kernel.read_screen(0, top), have_bottom = kernel.read_screen(1, bottom);
                win->present(have_top ? &top : nullptr, have_bottom ? &bottom : nullptr, want_shot ? &shot : nullptr);
            }
            if (want_shot) {
                std::string f = ctl_file;
                if (f.empty()) {
                    f = window_shots[due].file;
                    std::swap(window_shots[due], window_shots[next_shot++]);
                }
                if (!shot.rgba.empty() && ctrhle::write_png(f, shot.width, shot.height, shot.rgba.data()))
                    std::fprintf(stderr, "3ds-run: window screenshot %s %ux%u at %.1f s, %llu frames\n", f.c_str(), shot.width, shot.height, now_s,
                                 (unsigned long long)now_frames);
                else
                    std::fprintf(stderr, "3ds-run: window screenshot %s failed\n", f.c_str());
            }
            next += std::chrono::microseconds(16667);
            std::this_thread::sleep_until(next);
            if (next < std::chrono::steady_clock::now()) next = std::chrono::steady_clock::now();
        }
        code = finished ? result.load() : 0;
#else
        std::fprintf(stderr, "3ds-run: this build has no window (SDL3 was not found when it was configured)\n");
        return 2;
#endif
    } else {
        code = kernel.wait(timeout);
    }
    if (wait_failed) code = 4;  // a `waitmem .. quit` timed out
    if (wav) wav->finish();
    for (const Dump& d : dumps) kernel.dump(d.addr, d.len, d.file);
    kernel.log_service_summary();
#ifdef ARM11_HAVE_SDL
    if (speaker) std::fprintf(stderr, "3ds-run: %s\n", speaker->stats().c_str());
#endif
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(code);  // other guest threads may be blocked in host waits: do not join them
}

}  // namespace arm11host
