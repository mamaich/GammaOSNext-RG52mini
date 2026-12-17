#version 450
// Motion smoothing: the 3D scene's polygons drawn at the DS's own pixels with each
// vertex's move since the frame before and the one before that (MotionSmooth::SetScene),
// so every pixel of the 3D layer knows how far its surface moved, in perspective
layout(location = 0) in vec3 aPos;      // x, y in DS pixels, depth 0..1
layout(location = 1) in vec4 aMoves;    // the move from the frame before (xy), the one before that (zw)
layout(location = 2) in float aW;       // the vertex's W (1: the moves spread flat on the screen)
layout(location = 0) out vec4 vMoves;

void main()
{
    gl_Position = vec4(aPos.x / 128.0 - 1.0, aPos.y / 96.0 - 1.0, aPos.z, 1.0) * aW;
    vMoves = aMoves;
}
