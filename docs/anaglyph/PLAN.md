# 3D anaglyph pictures

In 1.0: the one-photo conversion (`anaglyph.c`, the **3D** button on the transmit preview).
Still open: two photos (left + right) and floating template text.

## Planned features (TX panel, a "3D" switch)
1. **Two photos**: left + right picture (e.g. a phone moved 6-7 cm sideways), a slider for the depth
   (which depth sits in the screen plane).
2. **One photo**: estimated depth - sharp subject cut out (Laplacian sharpness + GrabCut), the
   ground nearer towards the bottom, blurred background behind; depth-image based rendering
   (far-to-near splatting, holes filled from the farther neighbour), black stereo window at the edges.
3. **Floating template text**: template objects drawn in front of the picture with their own disparity.

Half-colour anaglyph: red = luminance of the left view, green + blue = right view (less rivalry than
full colour). Red filter on the left eye. Comfortable disparity: about 2-4 % of the width at most.

## Findings from the tests (Dec 2026)
- Analog: Scottie / Martin (full-resolution sequential RGB) carry it best - fine at 30 dB, depth still
  visible at 10 dB, falls apart around 3 dB. PD and Robot 36 work (chroma halved vertically only,
  disparity is horizontal) but are noisier in colour. B/W modes: no.
- Digital: error-free, but JPEG 4:2:0 halves the chroma horizontally and blurs the red-cyan offset:
  for 3D pictures send without chroma subsampling (4:4:4) or at a higher quality.
- Check that the QRM speck filter does not treat thin red-cyan edges as specks (no problem in the
  simulation, verify on air).

## Prototypes (Python, numpy/OpenCV/Pillow)
- `render_scene.py` - ray-traced test scene, off-axis stereo cameras
- `photo_to_3d.py` - the one-photo conversion used for the bluethroat picture
