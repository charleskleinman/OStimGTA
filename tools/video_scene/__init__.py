"""OStimGTA Monocular Video-to-Scene Converter (`tools/video_scene`).

Implements the local pipeline specified in `OStimGTA-main-Video-TZ.md`:
  - `ingest`: FFmpeg/ffprobe PTS timeline, VFR->30Hz resampling, shot boundary detection
  - `models`: Pluggable model adapters (Multi-HMR 2 + Anny, extensible to SAM/ViPE/GEM-X)
  - `retarget`: Exact basis conversion & Anny->OStimGTA 52-slot world-delta retargeting
  - `project`: Staged project format (`project.json`, `shots`, `tracks`, `motion`, `scene.json`, `qa.json`)
  - `compiler`: Export to `.oanim` v2, scene JSON, `manifest.json`, and `contact_tracks.bin` (OCTK v1)
  - `cli`: `analyze`, `build`, `verify` commands
"""

SCHEMA_VERSION = "1.0"
__version__ = "0.1.0"
