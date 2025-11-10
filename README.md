# ffmpeg_resizer

A minimal C++ utility that demonstrates how to resize a video using the FFmpeg libraries (`libavformat`, `libavcodec`, `libswscale`, and `libavutil`).

## Prerequisites

Make sure the FFmpeg development packages are installed on your system. On Debian/Ubuntu based distributions this typically means:

```bash
sudo apt-get install libavformat-dev libavcodec-dev libavutil-dev libswscale-dev pkg-config cmake build-essential
```

## Build

```bash
cmake -S . -B build
cmake --build build
```

The resulting binary will be located at `build/ffmpeg_resizer`.

> **Note:** The repository includes a [GitHub Actions](.github/workflows/build.yml) workflow that builds the project on every
> push and pull request. This ensures the example stays compilable on a clean Ubuntu runner with the FFmpeg development
> packages installed via `apt`.

## Usage

```bash
./build/ffmpeg_resizer <input> <output> <width> <height>
```

For example, to resize a video to 1280x720:

```bash
./build/ffmpeg_resizer input.mp4 output_720p.mp4 1280 720
```

The program attempts to reuse the same frame rate as the input stream and will fall back to common defaults when information is unavailable. All decoding, scaling, and encoding is performed manually using the FFmpeg APIs to serve as a reference implementation.
