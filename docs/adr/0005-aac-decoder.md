# 0005: AAC-LC decoding for the DSP binary pipe: our own decoder, no dependency

Status: accepted

## Context

A title can hand AAC audio to the DSP: a decode request on the binary pipe (3dbrew "DSP AAC Decoder") names ADTS data in physical memory and two destination buffers, and expects PCM16 there and a response with the stream's sampling rate, channel count and sample count. The model answered those requests with an error and the title ended the run (`svcBreak`), so any scene with AAC audio was out of reach.

Two ways to decode:

1. an optional dependency (libfaad2 or FFmpeg's libavcodec) found at configure time, behind an interface, with an honest "AAC not available" error when absent;
2. a decoder of our own.

Neither library is on the build host, a configure-time branch means two behaviours to test and document, and the codecs are GPL/LGPL code whose version drift we would inherit. The part of AAC a 3DS title can send is small: the DSP firmware decodes AAC-LC in ADTS frames (the request carries no codec configuration, the ADTS header says everything) and the standard (ISO/IEC 14496-3, subpart 4) is public.

## Decision

Option 2: `ctrhle::aac::Decoder` (`hle/include/ctrhle/aac.hpp`, `hle/src/aac.cpp`), C++17, no dependency, behind a small interface (`decode(data, size, Frame&)`, `reset()`, `error()`) that the DSP model uses and the tests drive directly.

- Decoded: ADTS (with and without CRC), SCE, CPE, LFE (at most two channels), DSE/PCE/FIL skipped, all four window sequences, sine and KBD shapes, sections, scalefactors, Huffman spectra with escapes, pulse data, M/S, intensity stereo, perceptual noise substitution, TNS, the IMDCT (through an m/2-point complex FFT, not the O(m^2) sum), output rounded and clipped to 16 bits.
- Refused with a message (the model answers result 1): main-profile prediction and long-term prediction, gain control (SSR), coupling channels, several raw data blocks per ADTS frame, more than two channels. An SBR extension in a fill element is skipped: the output has the core's sampling rate (the DSP's sampling rate enum runs from 8 to 48 kHz).
- The decoder keeps the overlap of the previous frame between calls; the DSP model resets it at the binary pipe's *init* and at the audio pipe's *initialize*, and decodes every ADTS frame inside one request in order (a frame that fails after another succeeded ends the request there).
- Responses follow the Citra family's notes on the firmware (sampling rate as an enum, channel count, the request's size, samples per channel) with result 0; result 1 when nothing was decoded. Channel 1's buffer is written only for stereo frames. What the real firmware writes for mono is not documented; a title that reads the right buffer of a mono stream gets what it had there.

### Constant tables

The Huffman codebooks (11 spectral, the scalefactor book) and the scalefactor band offsets are constants of the standard, not code. They were taken from the table listing in FFmpeg's `libavcodec/aactab.c` (LGPL-2.1-or-later, compatible with this project's GPL-3.0-or-later) into `hle/src/aac_tables.cpp`, and the tests check them without trusting the source: every codebook is a complete prefix code (Kraft sum exactly 1), band offsets are increasing, multiples of 4 and end at the frame size, and streams that use every codebook decode like a reference does. The tuple of a spectral codebook entry is not stored: it is its index written in base 3, 9, 8, 13 or 17 (first value most significant), as in the standard. Everything else (windows, scalefactor gains, the IMDCT, the TNS lattice, the noise generator) is computed from the formulas.

## Verification

- `arm11_aac` (see the README): a small encoder in the test builds streams, a direct implementation of the standard's formulas (O(N^2) IMDCT, windows from their definitions with `std::cyl_bessel_i`, the lattice form of the TNS filter) is the reference. Decoder and reference agree to rounding (|difference| <= 0.52) for every codebook, all 13 sampling rates, both window shapes, all window sequences and groupings, pulses, TNS (long and short, both coefficient resolutions, with and without compression, both directions), M/S, intensity and noise-substitution energy.
- During development the decoder was also compared (not part of the test suite, nothing of it is stored) with FFmpeg's float AAC decoder on streams produced by FFmpeg's native encoder and by Fraunhofer FDK: 12 sampling rates from 8 to 96 kHz, mono and stereo, 16 to 512 kbit/s, transients (short windows), M/S, intensity, PNS, TNS, escape codes. The output matched to the rounding of the last bit (RMS difference 0.2887 = 1/sqrt(12), the rounding noise, maximum 0.5 LSB). That comparison found two bugs the formula reference could not (it shared my reading of the standard): the IMDCT twiddle phase, which only showed as 0.1% error, and the sign convention of TNS coefficients.
- The stream a title really sends (Tales of the Abyss, US cartridge, dumped with `3ds-run --dump-aac`, kept out of the repository): one ADTS frame per request, mono, 48 kHz, AAC-LC, 61 frames of 105 to 282 bytes (1.30 s, 62 464 samples, peak at full scale, RMS about -15 dBFS). The decoder and FFmpeg's decoder agree to 0.5 LSB (RMS difference 0.284, rounding only) once FFmpeg's skipped first frame is accounted for. This checks the numbers, not the sound quality.
- Not checked against an external decoder: pulse data and the skipped elements (no encoder emits them): hand-built streams only.

## Consequences

- The DSP binary pipe serves AAC decode requests in every build; no configure-time option.
- AAC encoding (3DS Sound app) is not provided and is answered with an error.
- The decoder is single-purpose: if a title ever needs HE-AAC or multichannel, this is where to extend it; the interface does not change.
- Decode cost is one 512-point FFT per channel and frame plus the Huffman decoding; negligible next to the software GPU.
