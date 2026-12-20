#!/usr/bin/env python3
"""mc2sb3: convert Minecraft Java Edition world data into a Scratch 3.0 SB3
project that renders the world with a pen-based software rasterizer."""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mc2sb3lib.anvil import NoChunksError, RegionError  # noqa: E402
from mc2sb3lib.assets import AssetError  # noqa: E402
from mc2sb3lib.convert import ConvertError, convert_world  # noqa: E402
from mc2sb3lib.mesh import MeshError  # noqa: E402
from mc2sb3lib.nbt import NBTError  # noqa: E402


def parse_center(text):
    parts = text.replace(" ", "").split(",")
    if len(parts) != 2:
        raise argparse.ArgumentTypeError("X,Z の形式で指定してください")
    try:
        return int(parts[0]), int(parts[1])
    except ValueError:
        raise argparse.ArgumentTypeError("X,Z は整数で指定してください")


def parse_camera(text):
    parts = text.split(",")
    if len(parts) != 5:
        raise argparse.ArgumentTypeError("x,y,z,yaw,pitch の 5 値で指定してください")
    try:
        return tuple(float(p) for p in parts)
    except ValueError:
        raise argparse.ArgumentTypeError("camera は数値で指定してください")


def build_parser():
    parser = argparse.ArgumentParser(
        prog="mc2sb3",
        description="Minecraft Java Edition のワールド (.mca) を Scratch 3 で閲覧できる SB3 に変換します。",
    )
    parser.add_argument("world", help="ワールドフォルダ / region フォルダ / .mca ファイル")
    parser.add_argument("-o", "--output", help="出力 SB3 (既定: <ワールド名>.sb3)")
    parser.add_argument("--center-chunk", type=parse_center, metavar="X,Z",
                        help="中心チャンク (既定: ワールドのスポーン地点)")
    parser.add_argument("--radius", type=int, default=2, metavar="N",
                        help="中心から読み込むチャンク半径 (既定: 2 → 5×5 チャンク)")
    parser.add_argument("--dimension", choices=("overworld", "nether", "end"), default="overworld",
                        help="ワールドフォルダを渡したときのディメンション (既定: overworld)")
    parser.add_argument("--y-min", type=int, default=None, help="含める最小 Y")
    parser.add_argument("--y-max", type=int, default=None, help="含める最大 Y")
    parser.add_argument("--resource-pack", metavar="PATH",
                        help="Java リソースパック (zip またはフォルダ)。平均色とブロックモデル/テクスチャの上書きに使う")
    parser.add_argument("--client-jar", metavar="PATH",
                        help="Minecraft クライアント JAR。含まれる blockstates / models / textures を使う "
                             "(環境変数 MC2SB3_CLIENT_JAR / MINECRAFT_JAR でも指定可能)")
    parser.add_argument("--models", action="store_true",
                        help="リソースパックのブロックモデルとテクスチャを使って描画する")
    parser.add_argument("--tex-size", type=int, choices=(8, 16), default=16,
                        help="Scratch に埋め込むテクスチャ 1 辺の画素数 (既定: 16)")
    parser.add_argument("--scale", type=int, choices=(1, 2, 3, 4), default=1,
                        help="内部解像度の分母 (1=480×360, 2=240×180, 3=160×120, 4=120×90; 既定: 1)")
    parser.add_argument("--fov", type=float, default=70.0, help="視野角 (度; 既定: 70)")
    parser.add_argument("--camera", type=parse_camera, metavar="x,y,z,yaw,pitch",
                        help="初期カメラ位置と向き (yaw=0 で +Z、pitch は上が正)")
    parser.add_argument("--title", help="HUD に表示するタイトル")
    parser.add_argument("--overview", action="store_true",
                        help="スポーン視点ではなく、選択範囲全体を見下ろす俯瞰カメラを使う")
    parser.add_argument("--no-shade", action="store_true", help="面ごとの陰影を無効にする")
    parser.add_argument("--no-partial", dest="include_partial", action="store_false",
                        default=True, help="Status が full のチャンクだけを使う")
    parser.add_argument("-q", "--quiet", action="store_true", help="進捗を表示しない")
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.radius < 0:
        parser.error("--radius は 0 以上にしてください")
    if args.fov <= 1 or args.fov >= 179:
        parser.error("--fov は 1〜179 の範囲にしてください")
    if args.client_jar is None:
        args.client_jar = os.environ.get("MC2SB3_CLIENT_JAR") or os.environ.get("MINECRAFT_JAR")
    if args.world.endswith(".sb3"):
        parser.error("入力はワールドまたは region (.mca) を指定してください")
    if args.models and not (args.resource_pack or args.client_jar):
        parser.error("--models には --resource-pack か --client-jar が必要です")
    output = args.output
    if output is None:
        base = os.path.basename(os.path.abspath(args.world).rstrip("/\\"))
        if base.endswith(".mca"):
            base = base[:-4]
        output = base + ".sb3"
    progress = None if args.quiet else (lambda message: print(message, file=sys.stderr, flush=True))
    try:
        result = convert_world(
            args.world, output,
            center_chunk=args.center_chunk,
            radius=args.radius,
            dimension=args.dimension,
            y_min=args.y_min,
            y_max=args.y_max,
            resource_pack=args.resource_pack,
            client_jar=args.client_jar,
            models=args.models,
            tex_size=args.tex_size,
            scale=args.scale,
            fov=args.fov,
            camera=args.camera,
            title=args.title,
            shade=not args.no_shade,
            include_partial=args.include_partial,
            overview=args.overview,
            progress=progress,
        )
    except (ConvertError, NoChunksError, RegionError, NBTError, MeshError, AssetError, OSError, ValueError) as exc:
        print("エラー: %s" % exc, file=sys.stderr)
        return 1
    print("生成しました: %s" % result["output"])
    print("  {:,} 面 / {:,} ブロック / {} チャンク / {}×{} / {:.2f}s".format(
        result["faces"], result["blocks"], result["chunks"],
        result["resolution"][0], result["resolution"][1], result["seconds"]))
    if result["camera"]:
        print("  初期カメラ: x={:.1f} y={:.1f} z={:.1f} yaw={:.1f} pitch={:.1f}".format(*result["camera"]))
    print("  描画: %s" % ("テクスチャ付きブロックモデル" if result.get("mode") == "textured" else "フラットカラー"))
    if result.get("unknown_blocks"):
        print("  色未定義のブロック: %d 種 (近似色で描画)" % len(result["unknown_blocks"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
