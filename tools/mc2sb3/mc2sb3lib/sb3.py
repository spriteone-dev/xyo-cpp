"""A tiny SB3 (Scratch 3 project) builder used by the mc2sb3 renderer.

The builder is intentionally independent from scratch-vm: it emits the same
JSON block format (input primitives 4/7/10/12, shadow flags, procedure
mutations) that Scratch 3 loads.
"""

from __future__ import annotations

import hashlib
import json
import zipfile


class NumIn:
    __slots__ = ("value",)

    def __init__(self, value):
        self.value = value


class StrIn:
    __slots__ = ("value",)

    def __init__(self, value):
        self.value = value


class BoolIn:
    __slots__ = ("value",)

    def __init__(self, value):
        self.value = value


class SubStack:
    __slots__ = ("nodes",)

    def __init__(self, nodes):
        self.nodes = nodes


class ShadowIn:
    __slots__ = ("value",)

    def __init__(self, value):
        self.value = value


def num(v):
    return NumIn(v)


def txt(v):
    return StrIn(v)


def boolean(v):
    return BoolIn(v)


def stack(*nodes):
    return SubStack(list(nodes))


def shadow(v):
    return ShadowIn(v)


class Ref:
    """Reference to a variable or list in a target."""

    __slots__ = ("name", "id", "kind")

    def __init__(self, name, id, kind="var"):
        self.name = name
        self.id = id
        self.kind = kind

    def __repr__(self):
        return "Ref(%s,%s)" % (self.kind, self.name)


class Block:
    __slots__ = ("id", "opcode", "inputs", "fields", "mutation", "shadow", "x", "y")

    def __init__(self, block_id, opcode, inputs=None, fields=None, mutation=None,
                 shadow=False, x=0, y=0):
        self.id = block_id
        self.opcode = opcode
        self.inputs = inputs or {}
        self.fields = fields or {}
        self.mutation = mutation
        self.shadow = shadow
        self.x = x
        self.y = y

    def __repr__(self):
        return "Block(%s,%s)" % (self.id, self.opcode)


class Procedure:
    def __init__(self, target, name, argnames, argids, proccode, warp):
        self.target = target
        self.name = name
        self.argnames = list(argnames)
        self.argids = list(argids)
        self.proccode = proccode
        self.warp = warp


def _fmt_num(value):
    if isinstance(value, bool):
        return "1" if value else "0"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        if value == int(value) and abs(value) < 1e15:
            return str(int(value))
        return repr(value)
    return str(value)


class TargetBuilder:
    def __init__(self, project, name, is_stage=False):
        self.project = project
        self.name = name
        self.is_stage = is_stage
        self.variables = {}
        self.lists = {}
        self.lists_by_name = {}
        self.blocks = {}
        self.procedures = {}
        self.root_scripts = []
        self.costumes = []
        self.sounds = []
        self.visible = True
        self.layer_order = 0
        self._block_counter = 0
        self._var_counter = 0
        self._list_counter = 0
        self._arg_counter = 0

    # ---- variables and lists ----
    def var(self, name, initial=0):
        if name in self.variables:
            raise ValueError("duplicate variable: %s" % name)
        self._var_counter += 1
        vid = "v%d" % self._var_counter
        self.variables[vid] = [name, initial]
        return Ref(name, vid, "var")

    def add_list(self, name, initial=None):
        if name in self.lists:
            raise ValueError("duplicate list: %s" % name)
        self._list_counter += 1
        lid = "l%d" % self._list_counter
        self.lists[lid] = [name, list(initial) if initial is not None else []]
        ref = Ref(name, lid, "list")
        self.lists_by_name[name] = ref
        return ref

    # ---- block construction helpers ----
    def _block(self, opcode, inputs=None, fields=None, mutation=None, shadow=False, x=0, y=0):
        self._block_counter += 1
        return Block("b%d" % self._block_counter, opcode, inputs, fields, mutation, shadow, x, y)

    @staticmethod
    def _field(name, value=None):
        return [name, value]

    @staticmethod
    def _var_field(ref):
        return [ref.name, ref.id]

    # ---- arithmetic and comparisons ----
    def add(self, a, b):
        return self._block("operator_add", {"NUM1": num(a), "NUM2": num(b)})

    def sub(self, a, b):
        return self._block("operator_subtract", {"NUM1": num(a), "NUM2": num(b)})

    def mul(self, a, b):
        return self._block("operator_multiply", {"NUM1": num(a), "NUM2": num(b)})

    def div(self, a, b):
        return self._block("operator_divide", {"NUM1": num(a), "NUM2": num(b)})

    def mod(self, a, b):
        return self._block("operator_mod", {"NUM1": num(a), "NUM2": num(b)})

    def round_(self, a):
        return self._block("operator_round", {"NUM": num(a)})

    def mathop(self, op, a):
        return self._block("operator_mathop", {"NUM": num(a)}, {"OPERATOR": [op, None]})

    def lt(self, a, b):
        return self._block("operator_lt", {"OPERAND1": txt(a), "OPERAND2": txt(b)})

    def gt(self, a, b):
        return self._block("operator_gt", {"OPERAND1": txt(a), "OPERAND2": txt(b)})

    def eq(self, a, b):
        return self._block("operator_equals", {"OPERAND1": txt(a), "OPERAND2": txt(b)})

    def and_(self, a, b):
        return self._block("operator_and", {"OPERAND1": boolean(a), "OPERAND2": boolean(b)})

    def or_(self, a, b):
        return self._block("operator_or", {"OPERAND1": boolean(a), "OPERAND2": boolean(b)})

    def not_(self, a):
        return self._block("operator_not", {"OPERAND": boolean(a)})

    def join(self, a, b):
        return self._block("operator_join", {"STRING1": txt(a), "STRING2": txt(b)})

    # ---- data ----
    def setv(self, ref, value):
        return self._block("data_setvariableto", {"VALUE": txt(value)},
                           {"VARIABLE": self._var_field(ref)})

    def changev(self, ref, delta):
        return self._block("data_changevariableby", {"VALUE": num(delta)},
                           {"VARIABLE": self._var_field(ref)})

    def list_clear(self, ref):
        return self._block("data_deletealloflist", {}, {"LIST": self._var_field(ref)})

    def list_add(self, ref, value):
        return self._block("data_addtolist", {"ITEM": txt(value)},
                           {"LIST": self._var_field(ref)})

    def list_replace(self, ref, index, value):
        return self._block("data_replaceitemoflist",
                           {"INDEX": NumIn(index), "ITEM": txt(value)},
                           {"LIST": self._var_field(ref)})

    def list_item(self, ref, index):
        return self._block("data_itemoflist", {"INDEX": NumIn(index)},
                           {"LIST": self._var_field(ref)})

    def list_length(self, ref):
        return self._block("data_lengthoflist", {}, {"LIST": self._var_field(ref)})

    def list_delete(self, ref, index):
        return self._block("data_deleteoflist", {"INDEX": NumIn(index)},
                           {"LIST": self._var_field(ref)})

    # ---- pen / motion ----
    def pen_clear(self):
        return self._block("pen_clear")

    def pen_down(self):
        return self._block("pen_penDown")

    def pen_up(self):
        return self._block("pen_penUp")

    def pen_color(self, value):
        return self._block("pen_setPenColorToColor", {"COLOR": StrIn(value)})

    def pen_size(self, value):
        return self._block("pen_setPenSizeTo", {"SIZE": NumIn(value)})

    def gotoxy(self, x, y):
        return self._block("motion_gotoxy", {"X": NumIn(x), "Y": NumIn(y)})

    def show(self):
        return self._block("looks_show")

    def hide(self):
        return self._block("looks_hide")

    # ---- control ----
    def _sub(self, nodes):
        flat = []
        for node in nodes:
            if isinstance(node, (list, tuple)):
                flat.extend(node)
            elif node is not None:
                flat.append(node)
        return SubStack(flat)

    def if_(self, cond, *body):
        return self._block("control_if", {"CONDITION": BoolIn(cond),
                                          "SUBSTACK": self._sub(body)})

    def ifelse(self, cond, body, else_body):
        return self._block("control_if_else", {"CONDITION": BoolIn(cond),
                                               "SUBSTACK": self._sub(body),
                                               "SUBSTACK2": self._sub(else_body)})

    def forever(self, *body):
        return self._block("control_forever", {"SUBSTACK": self._sub(body)})

    def repeat(self, times, *body):
        return self._block("control_repeat", {"TIMES": NumIn(times),
                                              "SUBSTACK": self._sub(body)})

    def repeat_until(self, cond, *body):
        return self._block("control_repeat_until", {"CONDITION": BoolIn(cond),
                                                    "SUBSTACK": self._sub(body)})

    def wait(self, seconds):
        return self._block("control_wait", {"DURATION": NumIn(seconds)})

    # ---- sensing ----
    def _key_menu(self, key):
        return self._block("sensing_keyoptions", {}, {"KEY_OPTION": [key, None]}, shadow=True)

    def keypressed(self, key):
        return self._block("sensing_keypressed", {"KEY_OPTION": ShadowIn(self._key_menu(key))})

    def timer(self):
        return self._block("sensing_timer")

    # ---- procedures ----
    def add_proc(self, name, argnames=(), warp=True):
        if name in self.procedures:
            raise ValueError("duplicate procedure: %s" % name)
        argnames = list(argnames)
        argids = []
        for _ in argnames:
            self._arg_counter += 1
            argids.append("a%d" % self._arg_counter)
        proccode = name + "".join(" %s" for _ in argnames)
        proc = Procedure(self, name, argnames, argids, proccode, warp)
        self.procedures[name] = proc
        return proc

    def arg(self, proc, argname):
        if argname not in proc.argnames:
            raise ValueError("unknown procedure argument: %s" % argname)
        return self._block("argument_reporter_string_number", {},
                           {"VALUE": [argname, None]})

    def _proc_mutation(self, proc, prototype):
        mutation = {
            "tagName": "mutation",
            "children": [],
            "proccode": proc.proccode,
            "argumentids": json.dumps(proc.argids, separators=(",", ":")),
            "warp": "true" if proc.warp else "false",
        }
        if prototype:
            mutation["argumentnames"] = json.dumps(proc.argnames, separators=(",", ":"))
            mutation["argumentdefaults"] = json.dumps([""] * len(proc.argnames),
                                                       separators=(",", ":"))
        return mutation

    def proc_def(self, proc, *body):
        proto = self._block("procedures_prototype", {}, {},
                            self._proc_mutation(proc, True), shadow=True)
        for argid, argname in zip(proc.argids, proc.argnames):
            reporter = self._block("argument_reporter_string_number", {},
                                   {"VALUE": [argname, None]}, shadow=True)
            proto.inputs[argid] = ShadowIn(reporter)
        definition = self._block("procedures_definition", {"custom_block": ShadowIn(proto)})
        self.root_scripts.append(([definition] + list(body), 0, 0))
        return definition

    def call(self, proc, *args):
        if len(args) != len(proc.argids):
            raise ValueError("wrong argument count for %s" % proc.name)
        inputs = {}
        for argid, value in zip(proc.argids, args):
            inputs[argid] = StrIn(value)
        return self._block("procedures_call", inputs, {},
                           self._proc_mutation(proc, False))

    # ---- top level ----
    def when_flag(self, *body):
        hat = self._block("event_whenflagclicked")
        self.root_scripts.append(([hat] + list(body), 0, 0))
        return hat

    def add_costume(self, name, data: bytes, fmt: str, center_x=240, center_y=180):
        digest = hashlib.md5(data).hexdigest()
        ext = fmt.lower()
        costume = {
            "name": name,
            "dataFormat": fmt,
            "assetId": digest,
            "md5ext": "%s.%s" % (digest, ext),
            "rotationCenterX": center_x,
            "rotationCenterY": center_y,
        }
        self.costumes.append(costume)
        self.project.assets[costume["md5ext"]] = data
        return costume

    # ---- serialization ----
    def _serialize_single(self, block, parent_id):
        if block.id in self.blocks:
            return
        self.blocks[block.id] = {}  # reserve
        out = {
            "opcode": block.opcode,
            "next": None,
            "parent": parent_id,
            "inputs": {},
            "fields": dict(block.fields),
            "shadow": bool(block.shadow),
            "topLevel": parent_id is None,
        }
        if parent_id is None:
            out["x"] = block.x
            out["y"] = block.y
        # Inputs first (they may recurse into expression blocks).
        for key, value in block.inputs.items():
            encoded = self._encode_input(value, block)
            if encoded is not None:
                out["inputs"][key] = encoded
        if block.mutation is not None:
            out["mutation"] = dict(block.mutation)
        self.blocks[block.id] = out

    def _encode_value(self, value, owner, shadow_kind):
        if isinstance(value, Block):
            self._serialize_single(value, owner.id)
            return [3, value.id, shadow_kind]
        if isinstance(value, Ref):
            if value.kind != "var":
                raise ValueError("list reference cannot be used as a value")
            return [3, [12, value.name, value.id], shadow_kind]
        if shadow_kind[0] == 10:
            return [1, [10, str(value)]]
        return [1, [shadow_kind[0], _fmt_num(value)]]

    def _encode_input(self, value, owner):
        if isinstance(value, NumIn):
            return self._encode_value(value.value, owner, [4, "0"])
        if isinstance(value, StrIn):
            return self._encode_value(value.value, owner, [10, ""])
        if isinstance(value, BoolIn):
            child = value.value
            if not isinstance(child, Block):
                raise TypeError("boolean input must be a block")
            self._serialize_single(child, owner.id)
            return [2, child.id]
        if isinstance(value, ShadowIn):
            child = value.value
            if not isinstance(child, Block):
                raise TypeError("shadow input must be a block")
            self._serialize_single(child, owner.id)
            return [1, child.id]
        if isinstance(value, SubStack):
            if not value.nodes:
                return None
            self._serialize_chain(value.nodes, owner.id)
            return [2, value.nodes[0].id]
        raise TypeError("unknown input wrapper: %r" % (value,))

    def _serialize_chain(self, nodes, parent_id, x=0, y=0):
        prev = parent_id
        for i, node in enumerate(nodes):
            self._serialize_single(node, prev)
            out = self.blocks[node.id]
            if i == 0 and parent_id is None:
                out["topLevel"] = True
                out["x"] = x
                out["y"] = y
            else:
                out["topLevel"] = False
            if i + 1 < len(nodes):
                out["next"] = nodes[i + 1].id
            else:
                out["next"] = None
            prev = node.id

    def serialize(self):
        for i, (nodes, x, y) in enumerate(self.root_scripts):
            self._serialize_chain(nodes, None, 40 + 10 * (i % 5), 40 + 20 * i)
        self.root_scripts = []

    def to_dict(self):
        self.serialize()
        base = {
            "isStage": self.is_stage,
            "name": self.name,
            "variables": self.variables,
            "lists": self.lists,
            "broadcasts": {},
            "blocks": self.blocks,
            "comments": {},
            "currentCostume": 0,
            "costumes": self.costumes,
            "sounds": self.sounds,
            "volume": 100,
            "layerOrder": self.layer_order,
        }
        if self.is_stage:
            base.update({
                "tempo": 60,
                "videoTransparency": 50,
                "videoState": "on",
                "textToSpeechLanguage": "",
            })
        else:
            base.update({
                "visible": self.visible,
                "x": 0,
                "y": 0,
                "size": 100,
                "direction": 90,
                "draggable": False,
                "rotationStyle": "all around",
            })
        return base


class Project:
    def __init__(self):
        self.assets = {}
        self.stage = TargetBuilder(self, "Stage", is_stage=True)
        self.stage.layer_order = 0
        self.sprites = []
        self.extensions = ["pen"]
        self.meta = {"semver": "3.0.0", "vm": "0.2.0", "agent": "mc2sb3"}
        self.monitors = []

    def add_sprite(self, name, visible=True):
        sprite = TargetBuilder(self, name, is_stage=False)
        sprite.visible = visible
        sprite.layer_order = len(self.sprites) + 1
        self.sprites.append(sprite)
        return sprite

    def to_dict(self):
        self.stage.serialize()
        for sprite in self.sprites:
            sprite.serialize()
        return {
            "targets": [self.stage.to_dict()] + [s.to_dict() for s in self.sprites],
            "monitors": self.monitors,
            "extensions": self.extensions,
            "meta": self.meta,
        }

    def write(self, path):
        data = self.to_dict()
        project_json = json.dumps(data, ensure_ascii=False, separators=(",", ":"))
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("project.json", project_json)
            written = set()
            for sprite in [self.stage] + self.sprites:
                for costume in sprite.costumes:
                    filename = costume["md5ext"]
                    if filename in written:
                        continue
                    written.add(filename)
                    payload = self.assets.get(filename, b"")
                    archive.writestr(filename, payload)
        return len(project_json)


__all__ = [
    "Project", "TargetBuilder", "Block", "Ref", "Procedure",
    "NumIn", "StrIn", "BoolIn", "SubStack", "ShadowIn",
    "num", "txt", "boolean", "stack", "shadow",
]
