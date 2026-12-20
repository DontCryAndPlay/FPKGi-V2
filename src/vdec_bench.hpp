#pragma once

// Decoder benchmark without AvPlayer (stage 1 of "decode the trailer ourselves"): download_options.txt vdec_bench=1 (libSceVideodec2, the
// compute decoder AvPlayer uses), 2 (libSceVideodec), 3 (both, one after the other). A few seconds after start-up it fetches the first
// vdec_bench_mb MB (default 12) of vdec_bench_url (an H.264 MP4, required), demuxes the H.264 track itself (moov: avcC, stsz,
// stsc, stco/co64, stss), turns the samples into Annex-B access units and feeds them to vdec_bench_inst decoder instances (1..3, each on
// its own thread, all decoding the same frames) as fast as they take them: no rendering, no audio. Logs "Vdec bench: ..." lines with the
// frames out per second, per instance and in total. vdec_bench_depth sets Videodec2's decodePipelineDepth (default 6).
void VdecBenchStart();
