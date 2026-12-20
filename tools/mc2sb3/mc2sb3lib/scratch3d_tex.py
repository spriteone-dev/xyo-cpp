"""Generate a Scratch 3 viewer that samples per-pixel block textures.

This is a companion to :mod:`scratch3d`.  Geometry is stored exactly like the
flat-colour viewer, but every face also carries four UV coordinates and a
material id.  Materials are 16x16 (or 8x8) pre-tinted/pre-shaded textures; the
Scratch rasterizer interpolates perspective-correct U/Z and V/Z values and
looks up a pixel in the material texture before writing the depth/colour
buffers.  Transparent texture pixels (alpha < 128) are skipped, which gives
cut-out leaves and flowers for free.
"""

from __future__ import annotations

import math

from .scratch3d import STAGE_W, STAGE_H, make_hud_svg, make_sky_svg, scratch_pen_origins


def generate_textured_viewer(project, mesh, initial_camera, *, textures, tex_size=16,
                             width=480, height=360, fov=70.0, near=0.12,
                             title="Minecraft World Viewer", info_lines=(),
                             sprite_name="3D View", backdrop_svg=None, hud=True,
                             hud_svg=None):
    """Add a textured 3D viewer sprite to *project* and return it.

    ``mesh`` needs ``coords`` (12 lists), ``materials``, ``normals``,
    ``planes`` and ``uvs`` (8 lists).  ``textures`` is the flattened material
    pixel table (material id * tex_size*tex_size + row*tex_size + col).
    A pixel value of -1 means transparent.
    """
    if width <= 0 or height <= 0:
        raise ValueError("invalid framebuffer size")
    if width * height > 200000:
        raise ValueError("Scratch のリスト上限 (200000) を超える解像度です")
    if abs((width / height) - (STAGE_W / STAGE_H)) > 1e-6:
        raise ValueError("解像度は 4:3 にしてください (480x360 の約数倍)")
    if tex_size not in (8, 16):
        raise ValueError("tex_size は 8 または 16 にしてください")
    face_count = len(mesh.materials)
    if face_count == 0:
        raise ValueError("メッシュに面がありません")
    if face_count > 200000:
        raise ValueError("面数が Scratch のリスト上限 (200000) を超えています: %d" % face_count)
    material_count = max(mesh.materials) + 1
    stride = tex_size * tex_size
    if len(textures) > 200000:
        raise ValueError(
            "テクスチャデータが Scratch のリスト上限 (200000) を超えています: %d 要素 "
            "(--tex-size 8 か、より小さい範囲を試してください)" % len(textures))

    pen_scale = STAGE_W / float(width)
    x_origin, y_origin = scratch_pen_origins(pen_scale)
    focal_px = (height / 2.0) / math.tan(math.radians(fov) / 2.0)

    sprite = project.add_sprite(sprite_name, visible=False)

    # ---- lists -----------------------------------------------------------
    data_lists = {}
    for name, values in zip(
            ("v0x", "v0y", "v0z", "v1x", "v1y", "v1z", "v2x", "v2y", "v2z",
             "v3x", "v3y", "v3z"),
            mesh.coords):
        data_lists[name] = sprite.add_list(name, list(values))
    for name, values in zip(("v0u", "v0v", "v1u", "v1v", "v2u", "v2v",
                             "v3u", "v3v"), mesh.uvs):
        data_lists[name] = sprite.add_list(name, list(values))
    data_lists["fmat"] = sprite.add_list("fmat", list(mesh.materials))
    data_lists["fnorm"] = sprite.add_list("fnorm", list(mesh.normals))
    data_lists["fplane"] = sprite.add_list("fplane", list(mesh.planes))
    data_lists["tex_pixels"] = sprite.add_list("tex_pixels", list(textures))

    buf_size = width * height
    fb_stamp = sprite.add_list("fb_stamp", [0] * buf_size)
    fb_depth = sprite.add_list("fb_depth", [0] * buf_size)
    fb_color = sprite.add_list("fb_color", [0] * buf_size)

    tvx = sprite.add_list("tvx", [0, 0, 0, 0])
    tvy = sprite.add_list("tvy", [0, 0, 0, 0])
    tvz = sprite.add_list("tvz", [0, 0, 0, 0])
    tvu = sprite.add_list("tvu", [0, 0, 0, 0])
    tvv = sprite.add_list("tvv", [0, 0, 0, 0])
    psx = sprite.add_list("psx", [0, 0, 0, 0, 0])
    psy = sprite.add_list("psy", [0, 0, 0, 0, 0])
    psw = sprite.add_list("psw", [0, 0, 0, 0, 0])
    psu = sprite.add_list("psu", [0, 0, 0, 0, 0])
    psv = sprite.add_list("psv", [0, 0, 0, 0, 0])

    v = {}

    def var(name, initial=0):
        v[name] = sprite.var(name, initial)
        return v[name]

    for name, initial in (
            ("cam_x", initial_camera[0]), ("cam_y", initial_camera[1]),
            ("cam_z", initial_camera[2]), ("yaw", initial_camera[3]),
            ("pitch", initial_camera[4]),
            ("cos_yaw", 1), ("sin_yaw", 0), ("cos_pitch", 1), ("sin_pitch", 0),
            ("buf_w", width), ("buf_h", height), ("pen_scale", pen_scale),
            ("focal_px", focal_px), ("near_z", near),
            ("center_x", width / 2.0), ("center_y", height / 2.0),
            ("f_count", face_count), ("frame_no", 0),
            ("tex_size", tex_size), ("tex_stride", stride),
            ("face_i", 1), ("face_plane", 0), ("face_visible", 1),
            ("face_norm", 0), ("rel_x", 0), ("rel_y", 0), ("rel_z", 0),
            ("out_n", 0), ("edge_k", 1), ("edge_nk", 2),
            ("az", 0), ("bz", 0), ("ax", 0), ("ay", 0), ("bx", 0), ("by", 0),
            ("au", 0), ("av", 0), ("bu", 0), ("bv", 0), ("iu", 0), ("iv", 0),
            ("ix", 0), ("iy", 0), ("isect_t", 0), ("fan_j", 2),
            ("in_sy", 0), ("in_cy", 0), ("in_speed", 0.35),
            # triangle locals
            ("t_x0", 0), ("t_y0", 0), ("t_w0", 0), ("t_u0", 0), ("t_v0", 0),
            ("t_x1", 0), ("t_y1", 0), ("t_w1", 0), ("t_u1", 0), ("t_v1", 0),
            ("t_x2", 0), ("t_y2", 0), ("t_w2", 0), ("t_u2", 0), ("t_v2", 0),
            ("t_mat", 0), ("t_matbase", 0),
            ("t_area", 0), ("t_inv", 0), ("t_tmpx", 0), ("t_tmpy", 0),
            ("t_tmpw", 0), ("t_tmpu", 0), ("t_tmpv", 0),
            ("t_long", 0), ("t_short_top", 0), ("t_short_bot", 0),
            ("t_ymin", 0), ("t_ymax", 0), ("t_y", 0), ("t_syc", 0),
            ("t_xlong", 0), ("t_xshort", 0), ("t_xl", 0), ("t_xr", 0),
            ("t_xs", 0), ("t_xe", 0), ("t_px", 0), ("t_l0", 0), ("t_l1", 0),
            ("t_l2", 0), ("t_depth", 0), ("t_dstep", 0), ("t_idx", 0),
            ("t_uu", 0), ("t_vv", 0), ("t_ustep", 0), ("t_vstep", 0),
            ("t_tu", 0), ("t_tv", 0), ("t_tx", 0), ("t_ty", 0),
            ("t_pix", 0),
            # flush locals
            ("fl_row", 0), ("fl_idx", 1), ("fl_x", 0), ("fl_run", -1),
            ("fl_start", 0), ("fl_color", -1), ("fl_y", 0), ("fl_x1", 0),
            ("fl_x2", 0)):
        var(name, initial)

    # ---- procedures ------------------------------------------------------
    p_tri = sprite.add_proc(
        "raster_triangle_tex",
        ["tx0", "ty0", "tw0", "tu0", "tv0",
         "tx1", "ty1", "tw1", "tu1", "tv1",
         "tx2", "ty2", "tw2", "tu2", "tv2", "tmat"], warp=True)
    p_flush = sprite.add_proc("flush_framebuffer", [], warp=True)
    p_render = sprite.add_proc("render_frame", [], warp=True)

    X = lambda n: v[n]

    # ---- raster_triangle_tex --------------------------------------------
    tri_body = []
    for local, argname in (
            ("t_x0", "tx0"), ("t_y0", "ty0"), ("t_w0", "tw0"),
            ("t_u0", "tu0"), ("t_v0", "tv0"),
            ("t_x1", "tx1"), ("t_y1", "ty1"), ("t_w1", "tw1"),
            ("t_u1", "tu1"), ("t_v1", "tv1"),
            ("t_x2", "tx2"), ("t_y2", "ty2"), ("t_w2", "tw2"),
            ("t_u2", "tu2"), ("t_v2", "tv2"), ("t_mat", "tmat")):
        tri_body.append(sprite.setv(X(local), sprite.arg(p_tri, argname)))
    tri_body.append(sprite.setv(X("t_matbase"), sprite.mul(X("t_mat"), X("tex_stride"))))

    def area_expr():
        return sprite.sub(
            sprite.mul(sprite.sub(X("t_x1"), X("t_x0")),
                       sprite.sub(X("t_y2"), X("t_y0"))),
            sprite.mul(sprite.sub(X("t_x2"), X("t_x0")),
                       sprite.sub(X("t_y1"), X("t_y0"))))

    def swap_any(i, j):
        xi, yi, wi, ui, vi = (
            "t_x%d" % i, "t_y%d" % i, "t_w%d" % i, "t_u%d" % i, "t_v%d" % i)
        xj, yj, wj, uj, vj = (
            "t_x%d" % j, "t_y%d" % j, "t_w%d" % j, "t_u%d" % j, "t_v%d" % j)
        out = []
        for temp, a, b in (("t_tmpx", xi, xj), ("t_tmpy", yi, yj),
                           ("t_tmpw", wi, wj), ("t_tmpu", ui, uj),
                           ("t_tmpv", vi, vj)):
            out.extend([sprite.setv(X(temp), X(a)),
                        sprite.setv(X(a), X(b)),
                        sprite.setv(X(b), X(temp))])
        return out

    draw_row_cond = sprite.and_(
        sprite.not_(sprite.lt(X("t_syc"), X("t_y0"))),
        sprite.lt(X("t_syc"), X("t_y2")))
    row_inside = []
    row_inside.append(sprite.setv(
        X("t_xlong"),
        sprite.add(X("t_x0"), sprite.mul(sprite.sub(X("t_syc"), X("t_y0")), X("t_long")))))
    top_branch = [sprite.setv(
        X("t_xshort"),
        sprite.add(X("t_x0"), sprite.mul(sprite.sub(X("t_syc"), X("t_y0")), X("t_short_top"))))]
    bottom_branch = [sprite.setv(
        X("t_xshort"),
        sprite.add(X("t_x1"), sprite.mul(sprite.sub(X("t_syc"), X("t_y1")), X("t_short_bot"))))]
    row_inside.append(sprite.ifelse(sprite.lt(X("t_syc"), X("t_y1")), top_branch, bottom_branch))
    row_inside.append(sprite.ifelse(
        sprite.lt(X("t_xlong"), X("t_xshort")),
        [sprite.setv(X("t_xl"), X("t_xlong")), sprite.setv(X("t_xr"), X("t_xshort"))],
        [sprite.setv(X("t_xl"), X("t_xshort")), sprite.setv(X("t_xr"), X("t_xlong"))]))
    row_inside.append(sprite.setv(
        X("t_xs"), sprite.mathop("ceiling", sprite.sub(sprite.sub(X("t_xl"), 0.5), 0.000001))))
    row_inside.append(sprite.setv(
        X("t_xe"), sprite.mathop("floor", sprite.add(sprite.sub(X("t_xr"), 0.5), 0.000001))))
    row_inside.append(sprite.if_(sprite.lt(X("t_xs"), 0), [sprite.setv(X("t_xs"), 0)]))
    row_inside.append(sprite.if_(
        sprite.gt(X("t_xe"), sprite.sub(X("buf_w"), 1)),
        [sprite.setv(X("t_xe"), sprite.sub(X("buf_w"), 1))]))

    span_inside = []
    span_inside.append(sprite.setv(X("t_px"), sprite.add(X("t_xs"), 0.5)))
    l0_expr = sprite.sub(
        sprite.mul(sprite.sub(X("t_x1"), X("t_px")), sprite.sub(X("t_y2"), X("t_syc"))),
        sprite.mul(sprite.sub(X("t_x2"), X("t_px")), sprite.sub(X("t_y1"), X("t_syc"))))
    l1_expr = sprite.sub(
        sprite.mul(sprite.sub(X("t_x2"), X("t_px")), sprite.sub(X("t_y0"), X("t_syc"))),
        sprite.mul(sprite.sub(X("t_x0"), X("t_px")), sprite.sub(X("t_y2"), X("t_syc"))))
    span_inside.append(sprite.setv(X("t_l0"), l0_expr))
    span_inside.append(sprite.setv(X("t_l1"), l1_expr))
    span_inside.append(sprite.setv(X("t_l2"), sprite.sub(sprite.sub(X("t_area"), X("t_l0")), X("t_l1"))))
    depth_expr = sprite.mul(
        sprite.add(
            sprite.add(sprite.mul(X("t_l0"), X("t_w0")), sprite.mul(X("t_l1"), X("t_w1"))),
            sprite.mul(X("t_l2"), X("t_w2"))),
        X("t_inv"))
    span_inside.append(sprite.setv(X("t_depth"), depth_expr))
    u_expr = sprite.mul(
        sprite.add(
            sprite.add(sprite.mul(X("t_l0"), X("t_u0")), sprite.mul(X("t_l1"), X("t_u1"))),
            sprite.mul(X("t_l2"), X("t_u2"))),
        X("t_inv"))
    v_expr = sprite.mul(
        sprite.add(
            sprite.add(sprite.mul(X("t_l0"), X("t_v0")), sprite.mul(X("t_l1"), X("t_v1"))),
            sprite.mul(X("t_l2"), X("t_v2"))),
        X("t_inv"))
    span_inside.append(sprite.setv(X("t_uu"), u_expr))
    span_inside.append(sprite.setv(X("t_vv"), v_expr))
    span_inside.append(sprite.setv(
        X("t_idx"), sprite.add(sprite.add(sprite.mul(X("t_y"), X("buf_w")), X("t_xs")), 1)))

    depth_ok = sprite.or_(
        sprite.not_(sprite.eq(sprite.list_item(fb_stamp, X("t_idx")), X("frame_no"))),
        sprite.gt(X("t_depth"), sprite.list_item(fb_depth, X("t_idx"))))
    texture_lookup = [
        sprite.setv(X("t_tu"), sprite.div(X("t_uu"), X("t_depth"))),
        sprite.setv(X("t_tv"), sprite.div(X("t_vv"), X("t_depth"))),
        sprite.setv(
            X("t_tx"),
            sprite.mod(
                sprite.mathop("floor", sprite.mul(X("t_tu"), X("tex_size"))),
                X("tex_size"))),
        sprite.setv(
            X("t_ty"),
            sprite.mod(
                sprite.mathop("floor", sprite.mul(X("t_tv"), X("tex_size"))),
                X("tex_size"))),
        sprite.setv(
            X("t_pix"),
            sprite.list_item(
                data_lists["tex_pixels"],
                sprite.add(
                    sprite.add(
                        X("t_matbase"),
                        sprite.mul(X("t_ty"), X("tex_size"))),
                    sprite.add(X("t_tx"), 1)))),
        sprite.if_(sprite.not_(sprite.lt(X("t_pix"), 0)), [
            sprite.list_replace(fb_stamp, X("t_idx"), X("frame_no")),
            sprite.list_replace(fb_depth, X("t_idx"), X("t_depth")),
            sprite.list_replace(fb_color, X("t_idx"), X("t_pix")),
        ]),
    ]
    span_inside.append(sprite.repeat(
        sprite.add(sprite.sub(X("t_xe"), X("t_xs")), 1),
        [sprite.if_(depth_ok, texture_lookup)],
        sprite.changev(X("t_depth"), X("t_dstep")),
        sprite.changev(X("t_uu"), X("t_ustep")),
        sprite.changev(X("t_vv"), X("t_vstep")),
        sprite.changev(X("t_idx"), 1)))
    row_inside.append(sprite.if_(sprite.not_(sprite.gt(X("t_xs"), X("t_xe"))), span_inside))

    row_inner = [sprite.setv(X("t_syc"), sprite.add(X("t_y"), 0.5)),
                 sprite.if_(draw_row_cond, row_inside)]
    row_loop = sprite.repeat(
        sprite.add(sprite.sub(X("t_ymax"), X("t_ymin")), 1),
        row_inner,
        sprite.changev(X("t_y"), 1))

    scan_body = []
    scan_body.append(sprite.setv(X("t_ymin"), sprite.mathop("floor", X("t_y0"))))
    scan_body.append(sprite.setv(
        X("t_ymax"), sprite.sub(sprite.mathop("ceiling", X("t_y2")), 1)))
    scan_body.append(sprite.if_(sprite.lt(X("t_ymin"), 0), [sprite.setv(X("t_ymin"), 0)]))
    scan_body.append(sprite.if_(
        sprite.gt(X("t_ymax"), sprite.sub(X("buf_h"), 1)),
        [sprite.setv(X("t_ymax"), sprite.sub(X("buf_h"), 1))]))
    scan_body.append(sprite.if_(
        sprite.not_(sprite.gt(X("t_ymin"), X("t_ymax"))),
        [sprite.setv(X("t_y"), X("t_ymin")), row_loop]))

    inner = []
    inner.append(sprite.if_(sprite.lt(X("t_area"), 0), [
        *swap_any(1, 2),
        sprite.setv(X("t_area"), sprite.sub(0, X("t_area"))),
    ]))
    inner.append(sprite.if_(sprite.gt(X("t_y0"), X("t_y1")), swap_any(0, 1)))
    inner.append(sprite.if_(sprite.gt(X("t_y1"), X("t_y2")), swap_any(1, 2)))
    inner.append(sprite.if_(sprite.gt(X("t_y0"), X("t_y1")), swap_any(0, 1)))
    inner.append(sprite.setv(X("t_inv"), sprite.div(1, X("t_area"))))
    inner.append(sprite.setv(
        X("t_dstep"),
        sprite.mul(
            sprite.add(
                sprite.add(
                    sprite.mul(sprite.sub(X("t_y1"), X("t_y2")), X("t_w0")),
                    sprite.mul(sprite.sub(X("t_y2"), X("t_y0")), X("t_w1"))),
                sprite.mul(sprite.sub(X("t_y0"), X("t_y1")), X("t_w2"))),
            X("t_inv"))))
    inner.append(sprite.setv(
        X("t_ustep"),
        sprite.mul(
            sprite.add(
                sprite.add(
                    sprite.mul(sprite.sub(X("t_y1"), X("t_y2")), X("t_u0")),
                    sprite.mul(sprite.sub(X("t_y2"), X("t_y0")), X("t_u1"))),
                sprite.mul(sprite.sub(X("t_y0"), X("t_y1")), X("t_u2"))),
            X("t_inv"))))
    inner.append(sprite.setv(
        X("t_vstep"),
        sprite.mul(
            sprite.add(
                sprite.add(
                    sprite.mul(sprite.sub(X("t_y1"), X("t_y2")), X("t_v0")),
                    sprite.mul(sprite.sub(X("t_y2"), X("t_y0")), X("t_v1"))),
                sprite.mul(sprite.sub(X("t_y0"), X("t_y1")), X("t_v2"))),
            X("t_inv"))))
    inner.append(sprite.setv(
        X("t_long"), sprite.div(sprite.sub(X("t_x2"), X("t_x0")), sprite.sub(X("t_y2"), X("t_y0")))))
    inner.append(sprite.ifelse(
        sprite.gt(X("t_y1"), X("t_y0")),
        [sprite.setv(X("t_short_top"),
                     sprite.div(sprite.sub(X("t_x1"), X("t_x0")), sprite.sub(X("t_y1"), X("t_y0"))))],
        [sprite.setv(X("t_short_top"), 0)]))
    inner.append(sprite.ifelse(
        sprite.gt(X("t_y2"), X("t_y1")),
        [sprite.setv(X("t_short_bot"),
                     sprite.div(sprite.sub(X("t_x2"), X("t_x1")), sprite.sub(X("t_y2"), X("t_y1"))))],
        [sprite.setv(X("t_short_bot"), 0)]))
    inner.extend(scan_body)

    tri_body.append(sprite.setv(X("t_area"), area_expr()))
    tri_body.append(sprite.if_(sprite.not_(sprite.eq(X("t_area"), 0)), inner))
    sprite.proc_def(p_tri, *tri_body)

    # ---- flush_framebuffer ----------------------------------------------
    def draw_run(end_expr):
        return [
            # Pen endpoints are buffer-pixel centres.  x_origin/y_origin
            # already compensate for scratch-render's +0.5 quirk for widths 1
            # and 3, so each horizontal run stays within its own pixel row.
            sprite.setv(X("fl_x1"), sprite.add(
                x_origin, sprite.mul(sprite.add(X("fl_start"), 0.5), X("pen_scale")))),
            sprite.setv(X("fl_x2"), sprite.add(
                x_origin, sprite.mul(sprite.add(end_expr, 0.5), X("pen_scale")))),
            sprite.pen_color(X("fl_run")),
            sprite.gotoxy(X("fl_x1"), X("fl_y")),
            sprite.pen_down(),
            sprite.gotoxy(X("fl_x2"), X("fl_y")),
            sprite.pen_up(),
        ]

    def draw_current_run():
        return draw_run(sprite.sub(X("fl_x"), 1))

    pixel_loop = [
        sprite.ifelse(
            sprite.eq(sprite.list_item(fb_stamp, X("fl_idx")), X("frame_no")),
            [sprite.setv(X("fl_color"), sprite.list_item(fb_color, X("fl_idx")))],
            [sprite.setv(X("fl_color"), -1)]),
        sprite.if_(sprite.not_(sprite.eq(X("fl_color"), X("fl_run"))), [
            sprite.if_(sprite.not_(sprite.eq(X("fl_run"), -1)), draw_current_run()),
            sprite.setv(X("fl_run"), X("fl_color")),
            sprite.setv(X("fl_start"), X("fl_x")),
        ]),
        sprite.changev(X("fl_x"), 1),
        sprite.changev(X("fl_idx"), 1),
    ]
    flush_body = [
        sprite.pen_clear(),
        sprite.setv(X("fl_row"), 0),
        sprite.setv(X("fl_idx"), 1),
        sprite.repeat(
            X("buf_h"),
            sprite.setv(X("fl_y"), sprite.sub(
                y_origin, sprite.mul(sprite.add(X("fl_row"), 0.5), X("pen_scale")))),
            sprite.setv(X("fl_run"), -1),
            sprite.setv(X("fl_start"), 0),
            sprite.setv(X("fl_x"), 0),
            sprite.repeat(X("buf_w"), *pixel_loop),
            sprite.if_(sprite.not_(sprite.eq(X("fl_run"), -1)),
                       draw_run(sprite.sub(X("buf_w"), 1))),
            sprite.changev(X("fl_row"), 1)),
    ]
    sprite.proc_def(p_flush, *flush_body)

    # ---- render_frame ----------------------------------------------------
    render_body = [
        sprite.changev(X("frame_no"), 1),
        sprite.setv(X("cos_yaw"), sprite.mathop("cos", X("yaw"))),
        sprite.setv(X("sin_yaw"), sprite.mathop("sin", X("yaw"))),
        sprite.setv(X("cos_pitch"), sprite.mathop("cos", X("pitch"))),
        sprite.setv(X("sin_pitch"), sprite.mathop("sin", X("pitch"))),
    ]

    def corner_exprs(c):
        return (sprite.list_item(data_lists["v%d" % c + "x"], X("face_i")),
                sprite.list_item(data_lists["v%d" % c + "y"], X("face_i")),
                sprite.list_item(data_lists["v%d" % c + "z"], X("face_i")))

    def hide_cond(code):
        if code == 0:
            return sprite.not_(sprite.gt(X("cam_x"), X("face_plane")))
        if code == 1:
            return sprite.not_(sprite.lt(X("cam_x"), X("face_plane")))
        if code == 2:
            return sprite.not_(sprite.gt(X("cam_y"), X("face_plane")))
        if code == 3:
            return sprite.not_(sprite.lt(X("cam_y"), X("face_plane")))
        if code == 4:
            return sprite.not_(sprite.gt(X("cam_z"), X("face_plane")))
        return sprite.not_(sprite.lt(X("cam_z"), X("face_plane")))

    cull_body = [sprite.setv(X("face_visible"), 1)]
    nested = [sprite.if_(hide_cond(5), sprite.setv(X("face_visible"), 0))]
    for code in range(4, -1, -1):
        hide_block = sprite.if_(hide_cond(code), sprite.setv(X("face_visible"), 0))
        nested = [sprite.ifelse(sprite.eq(X("face_norm"), code), [hide_block], nested)]
    cull_body.extend(nested)

    transform = []
    for c in range(4):
        xexpr, yexpr, zexpr = corner_exprs(c)
        transform.append(sprite.setv(X("rel_x"), sprite.sub(xexpr, X("cam_x"))))
        transform.append(sprite.setv(X("rel_y"), sprite.sub(yexpr, X("cam_y"))))
        transform.append(sprite.setv(X("rel_z"), sprite.sub(zexpr, X("cam_z"))))
        transform.append(sprite.list_replace(
            tvx, c + 1,
            sprite.sub(
                sprite.mul(X("rel_x"), X("cos_yaw")),
                sprite.mul(X("rel_z"), X("sin_yaw")))))
        transform.append(sprite.list_replace(
            tvy, c + 1,
            sprite.sub(
                sprite.add(
                    sprite.mul(
                        sprite.mul(sprite.mul(X("rel_x"), X("sin_yaw")), X("sin_pitch")), -1),
                    sprite.mul(X("rel_y"), X("cos_pitch"))),
                sprite.mul(sprite.mul(X("rel_z"), X("cos_yaw")), X("sin_pitch")))))
        transform.append(sprite.list_replace(
            tvz, c + 1,
            sprite.add(
                sprite.add(
                    sprite.mul(sprite.mul(X("rel_x"), X("sin_yaw")), X("cos_pitch")),
                    sprite.mul(X("rel_y"), X("sin_pitch"))),
                sprite.mul(sprite.mul(X("rel_z"), X("cos_yaw")), X("cos_pitch")))))
        transform.append(sprite.list_replace(
            tvu, c + 1, sprite.list_item(data_lists["v%d" % c + "u"], X("face_i"))))
        transform.append(sprite.list_replace(
            tvv, c + 1, sprite.list_item(data_lists["v%d" % c + "v"], X("face_i"))))

    def append_projected(xexpr, yexpr, zexpr, uexpr, vexpr):
        return [
            sprite.changev(X("out_n"), 1),
            sprite.list_replace(
                psx, X("out_n"),
                sprite.add(X("center_x"),
                           sprite.div(sprite.mul(xexpr, X("focal_px")), zexpr))),
            sprite.list_replace(
                psy, X("out_n"),
                sprite.sub(X("center_y"),
                           sprite.div(sprite.mul(yexpr, X("focal_px")), zexpr))),
            sprite.list_replace(psw, X("out_n"), sprite.div(1, zexpr)),
            sprite.list_replace(psu, X("out_n"), sprite.div(uexpr, zexpr)),
            sprite.list_replace(psv, X("out_n"), sprite.div(vexpr, zexpr)),
        ]

    def append_b():
        return append_projected(X("bx"), X("by"), X("bz"), X("bu"), X("bv"))

    def append_intersection():
        return append_projected(X("ix"), X("iy"), X("near_z"), X("iu"), X("iv"))

    def compute_intersection():
        return [
            sprite.setv(
                X("isect_t"),
                sprite.div(sprite.sub(X("near_z"), X("az")), sprite.sub(X("bz"), X("az")))),
            sprite.setv(X("ix"), sprite.add(X("ax"), sprite.mul(sprite.sub(X("bx"), X("ax")), X("isect_t")))),
            sprite.setv(X("iy"), sprite.add(X("ay"), sprite.mul(sprite.sub(X("by"), X("ay")), X("isect_t")))),
            sprite.setv(X("iu"), sprite.add(X("au"), sprite.mul(sprite.sub(X("bu"), X("au")), X("isect_t")))),
            sprite.setv(X("iv"), sprite.add(X("av"), sprite.mul(sprite.sub(X("bv"), X("av")), X("isect_t")))),
        ]

    clip_loop = [
        sprite.setv(X("edge_nk"), sprite.add(X("edge_k"), 1)),
        sprite.if_(sprite.gt(X("edge_nk"), 4), sprite.setv(X("edge_nk"), 1)),
        sprite.setv(X("az"), sprite.list_item(tvz, X("edge_k"))),
        sprite.setv(X("bz"), sprite.list_item(tvz, X("edge_nk"))),
        sprite.setv(X("ax"), sprite.list_item(tvx, X("edge_k"))),
        sprite.setv(X("ay"), sprite.list_item(tvy, X("edge_k"))),
        sprite.setv(X("au"), sprite.list_item(tvu, X("edge_k"))),
        sprite.setv(X("av"), sprite.list_item(tvv, X("edge_k"))),
        sprite.setv(X("bx"), sprite.list_item(tvx, X("edge_nk"))),
        sprite.setv(X("by"), sprite.list_item(tvy, X("edge_nk"))),
        sprite.setv(X("bu"), sprite.list_item(tvu, X("edge_nk"))),
        sprite.setv(X("bv"), sprite.list_item(tvv, X("edge_nk"))),
        sprite.ifelse(
            sprite.not_(sprite.lt(X("az"), X("near_z"))),
            [sprite.ifelse(
                sprite.not_(sprite.lt(X("bz"), X("near_z"))),
                append_b(),
                [*compute_intersection(), *append_intersection()])],
            [sprite.if_(
                sprite.not_(sprite.lt(X("bz"), X("near_z"))),
                [*compute_intersection(), *append_intersection(), *append_b()])]),
        sprite.changev(X("edge_k"), 1),
    ]

    def tri_call(index_expr):
        def item(name, idx):
            return sprite.list_item(sprite.lists_by_name[name], idx)
        return sprite.call(
            p_tri,
            item("psx", 1), item("psy", 1), item("psw", 1),
            item("psu", 1), item("psv", 1),
            item("psx", index_expr), item("psy", index_expr), item("psw", index_expr),
            item("psu", index_expr), item("psv", index_expr),
            item("psx", sprite.add(index_expr, 1)),
            item("psy", sprite.add(index_expr, 1)),
            item("psw", sprite.add(index_expr, 1)),
            item("psu", sprite.add(index_expr, 1)),
            item("psv", sprite.add(index_expr, 1)),
            sprite.list_item(data_lists["fmat"], X("face_i")))

    fan_body = [
        sprite.setv(X("fan_j"), 2),
        sprite.repeat(
            sprite.sub(X("out_n"), 2),
            tri_call(X("fan_j")),
            sprite.changev(X("fan_j"), 1)),
    ]
    clip_and_draw = [
        sprite.setv(X("out_n"), 0),
        sprite.setv(X("edge_k"), 1),
        sprite.repeat(4, *clip_loop),
        sprite.if_(sprite.not_(sprite.lt(X("out_n"), 3)), fan_body),
    ]
    geometry_body = transform + clip_and_draw

    render_body.append(sprite.setv(X("face_i"), 1))
    render_body.append(sprite.repeat(
        X("f_count"),
        sprite.setv(X("face_plane"), sprite.list_item(data_lists["fplane"], X("face_i"))),
        sprite.setv(X("face_norm"), sprite.list_item(data_lists["fnorm"], X("face_i"))),
        cull_body,
        sprite.if_(sprite.not_(sprite.eq(X("face_visible"), 0)), geometry_body),
        sprite.changev(X("face_i"), 1)))
    render_body.append(sprite.call(p_flush))
    sprite.proc_def(p_render, *render_body)

    # ---- green flag: setup + render loop ---------------------------------
    setup = [
        sprite.hide(),
        sprite.pen_up(),
        sprite.pen_size(X("pen_scale")),
        sprite.pen_clear(),
        sprite.setv(X("cam_x"), initial_camera[0]),
        sprite.setv(X("cam_y"), initial_camera[1]),
        sprite.setv(X("cam_z"), initial_camera[2]),
        sprite.setv(X("yaw"), initial_camera[3]),
        sprite.setv(X("pitch"), initial_camera[4]),
    ]
    sprite.when_flag(*setup, sprite.forever(sprite.call(p_render)))

    # ---- green flag: keyboard input --------------------------------------
    mv = X("in_speed")
    input_body = [
        sprite.setv(X("in_sy"), sprite.mathop("sin", X("yaw"))),
        sprite.setv(X("in_cy"), sprite.mathop("cos", X("yaw"))),
        sprite.setv(X("in_speed"), 0.35),
        sprite.if_(sprite.keypressed("space"), sprite.setv(X("in_speed"), 1.0)),
        sprite.if_(sprite.keypressed("w"), [
            sprite.changev(X("cam_x"), sprite.mul(X("in_sy"), mv)),
            sprite.changev(X("cam_z"), sprite.mul(X("in_cy"), mv)),
        ]),
        sprite.if_(sprite.keypressed("s"), [
            sprite.changev(X("cam_x"), sprite.mul(sprite.mul(X("in_sy"), mv), -1)),
            sprite.changev(X("cam_z"), sprite.mul(sprite.mul(X("in_cy"), mv), -1)),
        ]),
        sprite.if_(sprite.keypressed("d"), [
            sprite.changev(X("cam_x"), sprite.mul(X("in_cy"), mv)),
            sprite.changev(X("cam_z"), sprite.mul(sprite.mul(X("in_sy"), mv), -1)),
        ]),
        sprite.if_(sprite.keypressed("a"), [
            sprite.changev(X("cam_x"), sprite.mul(sprite.mul(X("in_cy"), mv), -1)),
            sprite.changev(X("cam_z"), sprite.mul(X("in_sy"), mv)),
        ]),
        sprite.if_(sprite.keypressed("e"), sprite.changev(X("cam_y"), mv)),
        sprite.if_(sprite.keypressed("q"), sprite.changev(X("cam_y"), sprite.mul(mv, -1))),
        sprite.if_(sprite.keypressed("left arrow"), sprite.changev(X("yaw"), -3)),
        sprite.if_(sprite.keypressed("right arrow"), sprite.changev(X("yaw"), 3)),
        sprite.if_(sprite.keypressed("up arrow"), sprite.changev(X("pitch"), 2.5)),
        sprite.if_(sprite.keypressed("down arrow"), sprite.changev(X("pitch"), -2.5)),
        sprite.if_(sprite.gt(X("pitch"), 89), sprite.setv(X("pitch"), 89)),
        sprite.if_(sprite.lt(X("pitch"), -89), sprite.setv(X("pitch"), -89)),
    ]
    sprite.when_flag(sprite.forever(*input_body))

    # ---- costumes / backdrop --------------------------------------------
    if backdrop_svg is None:
        backdrop_svg = make_sky_svg()
    stage = project.stage
    if not stage.costumes:
        stage.add_costume("world", backdrop_svg.encode("utf-8"), "svg", 240, 180)
    sprite.add_costume("viewer", backdrop_svg.encode("utf-8"), "svg", 240, 180)

    if hud:
        if hud_svg is None:
            hud_svg = make_hud_svg(title, info_lines)
        hud_sprite = project.add_sprite("HUD", visible=True)
        hud_sprite.add_costume("hud", hud_svg.encode("utf-8"), "svg", 240, 180)

    return sprite


__all__ = ["generate_textured_viewer"]
