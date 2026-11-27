"""Package the six 20261016 Mods and a synthetic Android acceptance chart."""

import argparse
import json
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

MOD_IDS = (
    "ark.ext_notes",
    "ark.special_challenge",
    "ark.practice",
    "ark.custom_importer",
    "ark.specialscene_runtime",
    "ark.arctap_sfx_patch",
)
SONG_ID = "ark_legacy_acceptance"
SCORE_SONG_ID = "ark_legacy_score_fixture"


def archive(path, root, files):
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as package:
        for file in sorted(files):
            package.write(file, file.relative_to(root).as_posix())


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def build_song(directory, ffmpeg):
    song = directory / SONG_ID
    song.mkdir()
    (song / "video").mkdir()
    (song / "sound").mkdir()

    metadata = {
        "id": SONG_ID,
        "title_localized": {"en": "Legacy acceptance fixture"},
        "artist": "Test tones",
        "bpm": "120",
        "bpm_base": 120,
        "audioPreview": 2000,
        "audioPreviewEnd": 8000,
        "side": 0,
        "difficulties": [{"ratingClass": 2, "rating": 4}],
    }
    (song / "slst.txt").write_text(json.dumps({"songs": [metadata]}) + ",\n", encoding="utf-8")
    (song / "2.aff").write_text(
        """AudioOffset:0
-
timing(0,120.00,4.00);
allowmemes();
(4000,2);
(5000,3);
hold(6000,7600,4);
arc(8000,10300,0.00,1.00,s,0.20,0.80,0,none,false);
flick(12000,0.00,0.85,0.70,left);
flick(14000,0.15,1.00,0.70,right);
timing(16000,150.00,4.00);
timinggroup(noinput_anglex300_tracecol33ccff){
  timing(0,120.00,4.00);
  arc(16000,18000,0.20,0.90,s,0.10,0.90,0,none,true);
};
(20000,3);
arc(22000,25000,1.00,0.00,s,1.00,0.20,1,none,false);
archold(25200,26800,0.15,0.35,0.75,0.55,pair1);
archold(25200,26800,0.65,0.85,0.75,0.55,pair1);
(27000,4);
""",
        encoding="utf-8",
    )
    write_json(
        song / "specialscene.json",
        {
            "version": 1,
            "scenes": [{
                "id": SONG_ID,
                "repeatable": 1,
                "replay_conditions": {"all": []},
                "events": [
                    {"at_ms": 2000, "actions": [{"op": "show_hud", "enabled": False}]},
                    {"at_ms": 3000, "actions": [{"op": "show_hud", "enabled": True}]},
                    {"at_ms": 18000, "actions": [{"op": "play_audio", "file": "./sound/ping.ogg"}]},
                    {"at_ms": 29000, "actions": [{"op": "play_video", "file": "./video/test.mp4"}]},
                ],
            }],
        },
    )

    def media(*args):
        subprocess.run(
            [ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-y", *map(str, args)],
            check=True,
        )

    media("-f", "lavfi", "-i", "sine=frequency=220:duration=33", "-c:a", "libvorbis", song / "base.ogg")
    media("-f", "lavfi", "-i", "sine=frequency=880:duration=0.3", "-c:a", "libvorbis", song / "sound/ping.ogg")
    media("-f", "lavfi", "-i", "color=c=0x294764:s=256x256", "-frames:v", "1", "-threads", "1", song / "base.png")
    media("-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30:duration=2",
          "-c:v", "libx264", "-pix_fmt", "yuv420p", "-movflags", "+faststart", song / "video/test.mp4")
    return song


def build_score_song(root, extended_song):
    directory = root / SCORE_SONG_ID
    directory.mkdir()
    shutil.copyfile(extended_song / "base.ogg", directory / "base.ogg")
    shutil.copyfile(extended_song / "base.png", directory / "base.png")
    write_json(
        directory / "songlist.json",
        {
            "id": SCORE_SONG_ID,
            "title_localized": {"en": "Local score fixture"},
            "artist": "Test tones",
            "bpm": "120",
            "bpm_base": 120,
            "audioPreview": 2000,
            "audioPreviewEnd": 8000,
            "side": 0,
            "difficulties": [{"ratingClass": 2, "rating": 2}],
        },
    )
    (directory / "2.aff").write_text(
        "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(4000,2);\n(6000,3);\n(8000,4);\n(10000,5);\n",
        encoding="utf-8",
    )
    return directory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("build/acceptance/legacy-20261016"))
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    repository = Path(__file__).resolve().parents[1]
    search_roots = (
        repository / "examples",
        repository / "tests" / "fixtures" / "mods" / "legacy_20261016",
    )
    args.out.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=args.out) as stage_tmp:
        stage_root = Path(stage_tmp)
        files = []
        for mod_id in MOD_IDS:
            folder = next((root / mod_id for root in search_roots if (root / mod_id / "mod.json").is_file()), None)
            if folder is None:
                raise FileNotFoundError(f"Could not locate {mod_id} under examples/ or tests/fixtures/")
            manifest = json.loads((folder / "mod.json").read_text(encoding="utf-8"))
            if manifest["id"] != mod_id:
                raise ValueError(f"Unexpected mod ID in {folder}")
            dst = stage_root / mod_id
            dst.mkdir(parents=True, exist_ok=True)
            for rel_name in ("mod.json", manifest["entry_script"]):
                shutil.copyfile(folder / rel_name, dst / rel_name)
                files.append(dst / rel_name)
        archive(args.out / "ArkLegacy-20261016-Mods.zip", stage_root, files)

    with tempfile.TemporaryDirectory(dir=args.out) as temp:
        root = Path(temp)
        song = build_song(root, args.ffmpeg)
        score_song = build_score_song(root, song)
        archive(args.out / "ArkLegacy-20261016-Fixture.zip", root, (p for p in root.rglob("*") if p.is_file()))
        invalid = root / "malformed"
        invalid.mkdir()
        for name in ("2.aff", "base.ogg", "base.png"):
            shutil.copyfile(score_song / name, invalid / name)
        (invalid / "songlist").write_text('{"songs":[}', encoding="utf-8")
        archive(args.out / "ArkLegacy-20261016-Invalid.zip", root, invalid.iterdir())


if __name__ == "__main__":
    main()
