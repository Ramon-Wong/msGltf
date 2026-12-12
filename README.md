# msGltf: MilkShape 3D to glTF 2.0 exporter plugin

A plugin for **MilkShape 3D 1.8.x** (the classic low-poly modeler by chUmbaLum sd) that exports the open
model to a single binary glTF file (`.glb`), including **skeleton, vertex-to-joint bindings and animation**.
It was written for MilkShape 3D 1.8.4 on Windows 10 and built with a modern MinGW-w64 GCC, which is not
supposed to work with an MSVC-era plugin interface (see [Technical notes](#technical-notes) for how it does).

| Exported | Notes |
|---|---|
| Geometry | all meshes, positions, per-corner normals (vertices are split where normals differ), UVs |
| Materials | diffuse color and diffuse texture |
| Textures | embedded; JPEG/PNG as they are, BMP/TGA/GIF/PSD converted to PNG (via stb_image) |
| Skeleton | one node per joint, hierarchy from parent names, inverse bind matrices |
| Skinning | up to 4 joint influences per vertex (`JOINTS_0` / `WEIGHTS_0`) |
| Animation | keyframes as one glTF animation (translation and rotation channels per joint) |

The output passes the [Khronos glTF Validator](https://github.khronos.org/glTF-Validator/) and loads in Blender
and other viewers.

## Install (prebuilt DLL)

1. Copy `msGltf.dll` into the MilkShape 3D folder (next to `ms3d.exe`).
2. Start MilkShape, open a model and find **Export glTF (.glb)** in the Tools tab.
3. Click it, choose where to save. A summary shows what was written.

**Tip:** save the `.glb` in the folder that holds the model's textures. MilkShape only stores the
texture path you typed, so the plugin looks for each texture at that path, then relative to the output
folder, then by file name in the output folder.

## Build

You need a **32-bit** MinGW-w64 compiler (MilkShape 3D is a 32-bit program, so a 64-bit DLL will not load).
On Debian/Ubuntu: `sudo apt install g++-mingw-w64-i686`.

```
make stb                         # downloads stb_image.h and stb_image_write.h (public domain / MIT)
make                             # builds msGltf.dll and msBoneProbe.dll
make move DEST_DIR=/path/to/MilkShape
```

No MilkShape SDK is needed or included: the two small headers (`msPlugIn.h`, `msLib.h`) are written from scratch
and the model functions are looked up at runtime from `msModelLib.dll`.

## Settings

At the top of `msGltf.cpp`:

- `ANIM_FPS` (default `24`): MilkShape's plugin API does not expose the animation frame rate. Key times are frame
  numbers (starting at 1), converted to seconds with this value. Set it to your model's real rate.

Each export also writes `msGltf_log.txt` next to the `.glb`: a short step-by-step log that shows where things
stopped if MilkShape ever crashes.

## Known limitations and assumptions

- 32-bit MilkShape 3D 1.8.x only. Tested on 1.8.4 / Windows 10, with one rigged and animated model plus small test models.
- Exports the whole model (no selection), one animation clip, quaternion interpolation (MilkShape-era
  viewers often interpolate Euler angles instead; large rotations between sparse keys can differ slightly).
- Materials: diffuse color and diffuse texture only (no alpha, specular, emissive or normal maps).
- **Extra bone weights** (MilkShape 1.8's up to 4 bones per vertex) are read straight from memory using the layout of
  the `.ms3d` file format, and the primary bone receives the remainder. This is implemented and checked against a mock
  model, but it has **not** been verified against real multi-weight models. Please open an issue with an example if
  limbs look wrong at joints.
- If a bone or key accessor behaves differently than expected, the plugin skips animation (or falls back to a safe
  path) and says why in the summary instead of crashing.

## Included tools

`msBoneProbe.dll` is a read-only diagnostic tool. It writes a text report with the exports of `msModelLib.dll`,
every bone, keyframe and vertex binding, and a sanity check of the rotation convention. It is how the
quirks listed below were found, and it is useful for anyone writing their own MilkShape plugin.

## Technical notes

Things that are not obvious if you try this yourself:

1. **The C++ ABI differs between MSVC (MilkShape) and GCC.** A GCC class with a virtual destructor has *two* destructor
   vtable slots, MSVC has one, so the host's call to `GetType()` lands on a destructor. The plugin base class therefore
   has no virtual destructor and reserves slot 0 for a function with MSVC's "scalar deleting destructor" signature.
2. **Member functions must be `__thiscall`** (`this` in ECX), which GCC does not use by default on 32-bit Windows.
3. **Export names:** `CreatePlugIn` is exported undecorated through a `.def` file.
4. **The model API lives in `msModelLib.dll`, not in `ms3d.exe`.** The plugin resolves each function with
   `GetProcAddress`; no `.lib` is needed.
5. **Euler convention:** rotations are `Rz * Ry * Rx` (angles in radians), matrices are column-major, and an animated
   bone is `rest * key`. For glTF: rotation = `qRest * qKey`, translation = `restPos + R(rest) * keyPos`.
6. **Some accessor signatures are not documented.** Where they were unknown, the plugin calls them with sentinel-filled
   scratch buffers and detects what they wrote, or reads the host's structures directly after `IsBadReadPtr` checks.
7. Raw struct layouts (1-byte packed) used as a fallback: `msVertex` is 22 bytes (flags, xyz, uv, bone index);
   `msVertexEx` is 3 signed-byte bone ids, 3 byte weights (percent) and 2 extra words.

## Credits and disclaimer

- Uses [stb_image / stb_image_write](https://github.com/nothings/stb) by Sean Barrett (public domain / MIT).
- Struct layout notes from [xbdev.net's MilkShape plugin tutorial](https://www.xbdev.net/3dformats/milkshape/index.php).
- MilkShape 3D is a product of chUmbaLum sd. This project is unofficial and not affiliated with or endorsed by them.
  It contains no code or headers from the MilkShape SDK.

## License

MIT, see [LICENSE](LICENSE).
