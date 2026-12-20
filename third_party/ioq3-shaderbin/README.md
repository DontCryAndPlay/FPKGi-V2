# Piglet shader binaries (from ioq3 for PS4)

The PS4's retail Piglet (libScePigletv2VSH) has no GLSL compiler: shaders are loaded with
glShaderBinary. These four blobs come from https://github.com/Mayo1970/Ioquake3-PS4
(`fixes/shaderbin/`, commit d4c7912a, GPL-2.0-or-later like ioquake3), captured there with
glPigletGetShaderBinarySCE. File layout: 4-byte GLenum format (0x9270), then Piglet's container
(magic 71 bc 91 e8, the GLSL source, the compiled code).

- f508a9dc.bin / c610d721.bin: ioq3 renderergl2 "generic" vertex/fragment shader with no defines:
  gl_Position = u_ModelViewProjectionMatrix * attr_Position; var_Color = u_VertColor * attr_Color +
  u_BaseColor; gl_FragColor = texture2D(u_DiffuseMap, attr_TexCoord0) * var_Color (u_AlphaTest 0).
- 4acce61d.bin / ce749716.bin: a plain blit (a_pos in clip space, a_uv; texture2D(u_tex, v_uv)).

`python3 tools/make_gpu_shaders.py` turns them into src/gpu_shaders.inc.
