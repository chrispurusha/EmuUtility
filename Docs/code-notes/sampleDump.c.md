# sampleDump.c notes

The longer comments from `sampleDump.c`, moved here 2026-09-12 so the code reads cleanly. The code points at each as `// notes §k`. Verbatim and in file order; each is titled by what it documents.

## 1. `tpdf_dither()`

Triangular (TPDF) dither, +/-1 LSB, from a small deterministic generator.

Deterministic on purpose: the same file converts to the same bytes every time, so a transfer can
be diffed against a previous one. A hardware RNG would make every send of the same sample differ.

## 2. `sample_to_16()`

One sample of any supported width, normalised to signed 16-bit.

The guiding rule is that anything ALREADY in the target format passes through untouched — a 16-bit
file is sent bit for bit, with no rounding, no dither and no resampling to go wrong. Conversion
happens only where the source genuinely is not what the wire carries.

## 3. in `sample_to_16()`

Reducing depth, so round to nearest with dither rather than truncating. Truncation
biases every sample toward zero and turns quantisation error into harmonic
distortion that correlates with the signal; dithered rounding turns it into a steady
low-level hiss instead, which is the standard trade and much easier on the ear.

## 4. SDS words are offset binary

The MIDI Sample Dump Standard sends each word unsigned: 0x0000 is full negative, 0x8000 is silence. Until
2026-11-16 both directions moved the signed 16-bit value untouched, and because the two mistakes cancel, sending a
sample back to its own slot looked perfect. Measured on the E5000 Ultra that day with a known test signal sent on
its own: a -20 dBFS sine played back as a full-scale square wave, louder material folded over, and digital silence
became a full-scale DC step (a thump at note-on). So the encoder flips the sign bit on the way out and the decoder
flips it back on the way in; any sample fetched with GETSAMPLE before the fix is folded the same way.
