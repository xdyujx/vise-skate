"""Skate menu helper. Install beside Pillow and VISE's ttpf, dgtex and rhash modules."""

from io import BytesIO
import math
from pathlib import Path
import sys
import tempfile
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # pythonw -I: only load dependencies from the helper installation
from PIL import Image, ImageChops, ImageDraw, ImageOps, ImageTk
from deck_background import BackgroundEditor, DEFAULT_BG
import dgtex
import ttpf

RUNNER = HERE.parents[2]
TEXTURE = RUNNER / "mods/textures/vise_skate_graphic_test.dgtex"
GRAPHIC_KEY = 0xFFFF113743D6F8C7
SINGLE = "Single image"
PATTERNS = ("Repeat", "Mirror", "Brick", "Half-drop", "Checkerboard", "Alternate 180°", "Scales")


def load_image(path):
    with Image.open(path, formats=("PNG", "JPEG")) as image:
        if image.width * image.height > 48_000_000:
            raise ValueError("Choose an image up to 48 megapixels.")
        image = ImageOps.exif_transpose(image)
        # Keep PNG alpha until the last composite, so the color stays editable.
        if image.mode in ("RGBA", "RGB") and "transparency" not in image.info:
            return image
        return image.convert("RGBA")


def single_geometry(aspect, zoom, c, s):
    # A deck is one unit wide and four long. At 100% the rotated image fits.
    bw, bh = abs(c) * aspect + abs(s), abs(s) * aspect + abs(c)
    height = min(1 / bw, 4 / bh) * zoom / 100
    return height, bw * height, bh * height / 4


def travel(extent):
    # Move the center to either edge, or pan far enough to reveal oversize art.
    return max(1, extent - 1)


def align_offset(extent, direction):
    return round(direction * (1 - extent) * 100 / travel(extent))


def single_image(image, size, aspect, zoom, horizontal, vertical, c, s):
    height, width_fraction, length_fraction = single_geometry(aspect, zoom, c, s)
    ow, oh = size

    def center(offset, extent):
        # Snap the integer sliders to the exact edges at the alignment presets.
        if offset and abs(offset) == abs(align_offset(extent, 1)):
            return (1 + math.copysign(abs(1 - extent), offset)) / 2
        return (1 + offset * travel(extent) / 100) / 2

    cx, cy = ow * center(horizontal, width_fraction), oh * center(vertical, length_fraction)
    # Downsample before rotation for clean small lettering and fine lines.
    scale = min(1, 2 * height * max(ow, oh / 4) / image.height)
    if scale < 1:
        image = image.resize((max(1, round(image.width * scale)), max(1, round(image.height * scale))),
                             Image.Resampling.LANCZOS)
    # Inverse rotation in physical deck coordinates, even for the square export.
    sx, sy = image.width / (height * aspect), image.height / height
    ax, bx = c * sx / ow, s * sx * 4 / oh
    ay, by = -s * sy / ow, c * sy * 4 / oh
    if image.mode != "RGBA":
        image = image.convert("RGBA")
    return image.transform(size, Image.Transform.AFFINE, (
        ax, bx, image.width / 2 - ax * cx - bx * cy,
        ay, by, image.height / 2 - ay * cx - by * cy,
    ), resample=Image.Resampling.BICUBIC)


def layout(image, size, mode, zoom, horizontal, vertical, angle=0, background=DEFAULT_BG, aspect=None,
           spacing=0, overlap=0, overlap_axis="Rows"):
    """Preserve physical proportions on a 1:4 deck even though its texture is square."""
    result = background.copy() if isinstance(background, Image.Image) else Image.new("RGB", size, background)
    if mode == "Background only":
        return result
    art = artwork(image, size, mode, zoom, horizontal, vertical, angle, aspect, spacing, overlap, overlap_axis)
    result.paste(art, mask=art.getchannel("A"))
    return result


def scale_tip(tile, width, height, x, y):
    """Round the exposed lower edge, respecting alpha and partially cropped tiles."""
    mask = Image.new("L", tile.size)
    draw = ImageDraw.Draw(mask)
    draw.rectangle((-x, -y, width - x - 1, height // 2 - y), fill=255)
    draw.ellipse((-x, -y, width - x - 1, height - y - 1), fill=255)
    if tile.mode == "RGBA":
        mask = ImageChops.multiply(mask, tile.getchannel("A"))
    tile.putalpha(mask)


def artwork(image, size, mode, zoom, horizontal, vertical, angle, aspect, spacing, overlap, overlap_axis):
    # Work in deck widths. Cover the rotated deck's bounds before resampling,
    # so neither Fill nor tiled art acquires empty corners at intermediate angles.
    c = round(math.cos(math.radians(angle)), 12)
    s = round(math.sin(math.radians(angle)), 12)
    aspect = aspect or image.width / image.height
    if mode == SINGLE:
        return single_image(image, size, aspect, zoom, horizontal, vertical, c, s)
    bw, bh = abs(c) + 4 * abs(s), abs(s) + 4 * abs(c)
    scale = max(bw / aspect, bh) if mode == "Fill" else 1 / math.hypot(aspect * c, s)
    ow, oh = size
    w = round(bw * math.hypot(ow * c, oh * s / 4))
    h = round(bh * math.hypot(ow * s, oh * c / 4))
    tw = max(1, w * aspect * scale * zoom / (100 * bw))
    th = max(1, h * scale * zoom / (100 * bh))
    x = (w - tw) / 2 + (horizontal * c + vertical * s) * max(w, tw) / 200
    y = (h - th) / 2 + (vertical * c - horizontal * s) * max(h, th) / 200
    if mode == "Fill":
        x, y = min(0, max(w - tw, x)), min(0, max(h - th, y))
        spacing = overlap = 0
    across = overlap if overlap_axis in ("Columns", "Both") else 0
    down = overlap if overlap_axis in ("Rows", "Both") else 0
    dx = max(1, tw * (1 + (spacing - across) / 100))
    dy = max(1, th * (1 + (spacing - down) / 100))
    result = Image.new("RGBA", (w, h))
    # Keep fractional pitches until each edge is rasterized. Rounding a small
    # tile first would accumulate drift between the preview and the export.
    tiles = {}
    # Paint from bottom to top so each lower lip sits over the row below.
    # Include tiles with origins off-canvas whose overlapping edges are visible.
    rows = range(math.floor((-y - th) / dy - 0.5), math.ceil((h - y) / dy))
    columns = range(math.floor((-x - tw) / dx - 0.5), math.ceil((w - x) / dx))
    for j in reversed(rows):
        for i in columns:
            if mode == "Checkerboard" and (i + j) % 2:
                continue
            column = i + (0.5 if mode in ("Brick", "Scales") and j % 2 else 0)
            row = j + (0.5 if mode == "Half-drop" and i % 2 else 0)
            left, top = round(x + column * dx), round(y + row * dy)
            right = round(x + (column + 1) * dx - (dx - tw))
            bottom = round(y + (row + 1) * dy - (dy - th))
            a, b = max(0, left), max(0, top)
            end_x, end_y = min(w, right), min(h, bottom)
            if a >= end_x or b >= end_y:
                continue
            tile_w, tile_h = right - left, bottom - top
            flip_x, flip_y = mode == "Mirror" and i % 2, mode == "Mirror" and j % 2
            if mode == "Alternate 180°" and (i + j) % 2:
                flip_x = flip_y = True
            # Reuse small tiles; crop large artwork before resizing, even for panoramas.
            key = (tile_w, tile_h, flip_x, flip_y)
            small = tile_w * tile_h <= 256 * 256
            dest = (left, top) if small else (a, b)
            tile = tiles.get(key)
            if tile is None:
                if small:
                    tile = image.resize((tile_w, tile_h), Image.Resampling.LANCZOS)
                else:
                    u, r = (a - left) / tile_w, (end_x - left) / tile_w
                    v, t = (b - top) / tile_h, (end_y - top) / tile_h
                    if flip_x:
                        u, r = 1 - r, 1 - u
                    if flip_y:
                        v, t = 1 - t, 1 - v
                    box = (u * image.width, v * image.height, r * image.width, t * image.height)
                    tile = image.resize((end_x - a, end_y - b), Image.Resampling.LANCZOS, box)
                if flip_x:
                    tile = ImageOps.mirror(tile)
                if flip_y:
                    tile = ImageOps.flip(tile)
                if mode == "Scales":
                    scale_tip(tile, tile_w, tile_h, dest[0] - left, dest[1] - top)
                if small:
                    tiles[key] = tile
            if overlap and tile.mode == "RGBA":
                result.alpha_composite(tile, dest)
            else:
                result.paste(tile, dest)
    if angle % 90 == 0:
        return result.rotate(-angle, expand=True)
    ax, bx = c * w / bw / ow, s * w / bw * 4 / oh
    ay, by = -s * h / bh / ow, c * h / bh * 4 / oh
    return result.transform(size, Image.Transform.AFFINE, (
        ax, bx, (w - ax * ow - bx * oh) / 2,
        ay, by, (h - ay * ow - by * oh) / 2,
    ), resample=Image.Resampling.BICUBIC)


def save_texture(image, target):
    # Reuse the known-good add record: no pool scan, new keys, or model edits.
    template = dgtex.read_dgtex(target)
    if template["action"] != dgtex.ADD or template["key"] != GRAPHIC_KEY:
        raise ValueError("The installed texture does not belong to the skateboard overlay.")
    info = ttpf.descriptor_fields(template["record"])
    png = BytesIO()
    image.save(png, format="PNG")
    *_, raw, _layout = ttpf.encode_png(png, info["format"], info["mips"], template["align"],
                                        size=(info["width"], info["height"]))
    if len(raw) != len(template["data"]):
        raise ValueError("Encoded image does not match the installed texture format.")
    publish(target, {**template, "data": raw})
    return raw


def publish(target, template):
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staged = Path(tmp) / "deck.tmp"
        dgtex.write_dgtex(staged, **template)
        if dgtex.read_dgtex(staged) != template:
            raise ValueError("Could not verify saved graphic.")
        staged.replace(target)


def free_slot(count):
    for n in range(1, count + 1):
        name = f"vise_skate_graphic_live_{n}"
        target = TEXTURE.parent / "vise_skate_live" / (name + ".dgtex")
        blank = HERE / "slots" / (name + ".blank")
        if target.is_file() and blank.is_file() and target.read_bytes() == blank.read_bytes():
            return n, target
    return None


def fill_slot(slot, raw):
    n, target = slot
    template = dgtex.read_dgtex(target)
    if template["action"] != dgtex.ADD or any(template["data"]) or not any(raw):
        raise ValueError("Slot is not available")
    log = RUNNER / "vise.log"
    offset = log.stat().st_size
    publish(target, {**template, "data": raw})
    # An updated file alone doesn't mean the renderer has read it. Look for
    # the loader's acknowledgement of this key, then residency in its pool.
    filled = f"[vise-textures] filled placeholder {template['key']:016X} ".encode()
    resident = f"[vise-textures] base mips loaded for 1 added texture(s) in {template['pool_rel']}".encode()

    def loaded():
        with log.open("rb") as stream:
            stream.seek(offset)
            lines = stream.read(2 << 20)
        return resident in lines.partition(filled)[2]

    return loaded


def main():
    root = tk.Tk()
    root.withdraw()
    root.title("Skate  /  Deck graphic")
    root.attributes("-topmost", True)
    path = filedialog.askopenfilename(parent=root, title="Choose a skateboard graphic",
                                      filetypes=[("PNG or JPEG", "*.png *.jpg *.jpeg")])
    if not path:
        return 2
    try:
        source = load_image(path)
    except Exception as error:
        messagebox.showerror("Cannot open image", str(error), parent=root)
        return 1

    aspect = source.width / source.height
    preview = source
    if max(source.size) > 1200:
        ratio = 1200 / max(source.size)
        preview = source.resize(tuple(max(1, round(n * ratio)) for n in source.size), Image.Resampling.LANCZOS)
    outer = ttk.Frame(root, padding=16)
    outer.pack()
    canvas = ttk.Label(outer, anchor="center")
    canvas.grid(row=0, column=0, rowspan=5, padx=(0, 22))
    mode = tk.StringVar(value=SINGLE)
    pattern = tk.StringVar(value=PATTERNS[0])
    spacing = tk.IntVar(value=0)
    overlap = tk.IntVar(value=0)
    overlap_axis = tk.StringVar(value="Rows")
    zoom, x, y, angle = (tk.IntVar(value=n) for n in (100, 0, 0, 0))
    zoom_by_mode = {SINGLE: 100, "Fill": 100, "Tiles": 40, "Background only": 100}
    previous_mode = SINGLE
    count = int(sys.argv[2]) if len(sys.argv) == 3 and sys.argv[1] == "--live" else 0
    pending = sys.argv[1:] == ["--pending"]
    slot = free_slot(count)
    status = tk.StringVar(value=("Textures not ready. Save for next launch only." if pending else
                                 f"{count - slot[0] + 1} live changes left this session." if slot else
                                 "Save, then restart the game to apply."))
    exit_code = 2

    cached_pattern = cached_art = None

    def render(image, size):
        nonlocal cached_pattern, cached_art
        style = pattern.get() if mode.get() == "Tiles" else mode.get()
        args = (style, zoom.get(), x.get(), y.get(), angle.get())
        options = (aspect, spacing.get(), overlap.get(), overlap_axis.get())
        base = background.render(size)
        # Supersample tile edges so overlapping rows stay aligned at preview scale.
        # Editing color stops doesn't require generating all the tiles again.
        if style in PATTERNS and size == (128, 512):
            if cached_pattern != (args, options):
                layer = artwork(image, (512, 1024), *args, *options)
                cached_art = layer.resize(size, Image.Resampling.LANCZOS)
                cached_pattern = (args, options)
            base.paste(cached_art, mask=cached_art.getchannel("A"))
            return base
        return layout(image, size, *args, base, *options)

    def refresh(*_):
        deck = render(preview, (128, 512))
        mask = Image.new("L", deck.size)
        ImageDraw.Draw(mask).rounded_rectangle((0, 0, 127, 511), radius=63, fill=255)
        deck.putalpha(mask)
        ImageDraw.Draw(deck).rounded_rectangle((0, 0, 127, 511), radius=63, outline="#888888")
        canvas.photo = ImageTk.PhotoImage(deck)
        canvas.configure(image=canvas.photo)

    def dimensions():
        radians = math.radians(angle.get())
        return single_geometry(aspect, zoom.get(), math.cos(radians), math.sin(radians))[1:]

    def align(axis, direction):
        (x, y)[axis].set(align_offset(dimensions()[axis], direction))
        refresh()

    def fit():
        zoom.set(40 if mode.get() == "Tiles" else 100)
        x.set(0)
        y.set(0)
        refresh()

    def change_pattern(event):
        if pattern.get() == "Scales":
            spacing.set(0)
            overlap.set(50)
            overlap_axis.set("Rows")
        refresh()

    def change_mode():
        nonlocal previous_mode
        zoom_by_mode[previous_mode] = zoom.get()
        previous_mode = mode.get()
        single = mode.get() == SINGLE
        tiled = mode.get() == "Tiles"
        only_bg = mode.get() == "Background only"
        size_slider.configure(from_=5 if single else 10 if tiled else 50)
        zoom.set(zoom_by_mode[mode.get()])
        size_title.configure(text="Tile size (%)" if tiled else "Size (%)" if single else "Zoom (%)")
        fit_button.configure(text="Fit & center" if single else "Reset size & center")
        for slider in sliders:
            slider.configure(state="disabled" if only_bg else "normal")
        fit_button.configure(state="disabled" if only_bg else "normal")
        if tiled:
            tile_controls.grid()
        else:
            tile_controls.grid_remove()
        canvas.configure(cursor="fleur" if single else "")
        hint.configure(text={
            SINGLE: "Drag the image on the deck to move it.",
            "Tiles": "Spacing pulls tiles apart. Overlap brings them closer.",
            "Fill": "Transparent areas show the background.",
            "Background only": "Choose a solid color or gradient on the Background tab.",
        }[mode.get()])
        for group in align_groups:
            if single:
                group.grid()
            else:
                group.grid_remove()
        refresh()

    drag_start = None

    def start_drag(event):
        nonlocal drag_start
        drag_start = (event.x, event.y, x.get(), y.get()) if mode.get() == SINGLE else None

    def drag(event):
        if drag_start is None or mode.get() != SINGLE:
            return
        left, top, initial_x, initial_y = drag_start
        w, h = dimensions()
        for var, initial, delta, length in (
            (x, initial_x, event.x - left, canvas.photo.width() * travel(w)),
            (y, initial_y, event.y - top, canvas.photo.height() * travel(h)),
        ):
            var.set(max(-100, min(100, round(initial + 200 * delta / length))))
        refresh()

    canvas.bind("<Button-1>", start_drag)
    canvas.bind("<B1-Motion>", drag)

    def restart_notice():
        reason = ("The game's deck textures aren't ready. No live slot was used." if pending else
                  "The game didn't confirm the live update." if slot else
                  "No live image slots are available.")
        messagebox.showinfo("Graphic saved", reason + "\nYour image was saved for the next launch.", parent=root)
        root.destroy()

    def wait_for_image(loaded, deadline):
        nonlocal exit_code
        try:
            if loaded():
                exit_code = 10 + slot[0]
                root.destroy()
                return
        except OSError:
            pass
        if time.monotonic() >= deadline:
            restart_notice()
        else:
            root.after(150, wait_for_image, loaded, deadline)

    def save():
        nonlocal exit_code
        if not background.apply_hex():
            return
        status.set("Encoding image...")
        root.update_idletasks()
        try:
            raw = save_texture(render(source, (1024, 1024)), TEXTURE)
        except Exception as error:
            status.set("Save failed. Original graphic kept.")
            messagebox.showerror("Cannot save graphic", str(error), parent=root)
            return
        exit_code = 0
        if slot:
            try:
                loaded = fill_slot(slot, raw)
            except (OSError, ValueError):
                return restart_notice()
            save_button.state(["disabled"])
            status.set("Saved. Waiting for the game to load the image...")
            root.after(150, wait_for_image, loaded, time.monotonic() + 10)
        else:
            restart_notice()

    ttk.Label(outer, text="Deck underside", font=("Segoe UI", 16, "bold")).grid(row=0, column=1, sticky="w")
    ttk.Label(outer, text=Path(path).name, width=48).grid(row=1, column=1, sticky="w", pady=(0, 8))
    tabs = ttk.Notebook(outer)
    tabs.grid(row=2, column=1, sticky="ew")
    panel = ttk.Frame(tabs, padding=12)
    panel.columnconfigure(1, weight=1)
    tabs.add(panel, text="  Artwork  ")
    background = BackgroundEditor(tabs, refresh)
    tabs.add(background, text="  Background  ")
    modes = ttk.Frame(panel)
    modes.grid(row=2, column=1, sticky="w")
    for name in (SINGLE, "Fill", "Tiles", "Background only"):
        ttk.Radiobutton(modes, text=name, variable=mode, value=name, command=change_mode).pack(side="left", padx=4)
    tile_controls = ttk.Frame(panel)
    tile_controls.grid(row=3, column=1, sticky="ew", pady=(4, 0))
    patterns = ttk.Combobox(tile_controls, textvariable=pattern, state="readonly", values=PATTERNS, width=17)
    patterns.grid(row=0, column=0, sticky="ew", padx=(0, 10))
    patterns.bind("<<ComboboxSelected>>", change_pattern)
    axes = ttk.Combobox(tile_controls, textvariable=overlap_axis, state="readonly", values=("Rows", "Columns", "Both"))
    axes.grid(row=1, column=0, sticky="ew", padx=(0, 10))
    axes.bind("<<ComboboxSelected>>", refresh)
    tile_controls.columnconfigure(2, weight=1)
    for i, (title, var, high) in enumerate((("Spacing (%)", spacing, 150), ("Overlap (%)", overlap, 75))):
        ttk.Label(tile_controls, text=title).grid(row=i, column=1, sticky="w")
        tk.Scale(tile_controls, variable=var, from_=0, to=high, orient="horizontal", length=150,
                 command=refresh).grid(row=i, column=2, sticky="ew")
    align_groups = []
    sliders = []
    for i, (title, var, low, high) in enumerate((
        ("Size (%)", zoom, 5, 300), ("Horizontal", x, -100, 100), ("Vertical", y, -100, 100),
        ("Rotation (°)", angle, -180, 180),
    )):
        header = ttk.Frame(panel)
        header.grid(row=4 + i * 2, column=1, sticky="ew")
        label = ttk.Label(header, text=title)
        label.grid(row=0, column=0, sticky="w")
        header.columnconfigure(0, weight=1)
        if i in (1, 2):
            group = ttk.Frame(header)
            group.grid(row=0, column=1)
            align_groups.append(group)
            names = ("Left", "Center", "Right") if i == 1 else ("Top", "Middle", "Bottom")
            for direction, name in enumerate(names, -1):
                ttk.Button(group, text=name, width=8, command=lambda a=i-1, d=direction: align(a, d)).pack(side="left")
        slider = tk.Scale(panel, variable=var, from_=low, to=high, orient="horizontal", length=400,
                          resolution=1, command=refresh)
        slider.grid(row=5 + i * 2, column=1, sticky="ew")
        slider.bind("<Button-1>", lambda event: event.widget.focus_set(), add="+")
        sliders.append(slider)
        if i == 0:
            size_title, size_slider = label, slider
            fit_button = ttk.Button(header, text="Fit & center", command=fit)
            fit_button.grid(row=0, column=1)
    hint = ttk.Label(panel)
    hint.grid(row=12, column=1, sticky="w")
    ttk.Label(outer, textvariable=status).grid(row=3, column=1, sticky="w", pady=6)
    buttons = ttk.Frame(outer)
    buttons.grid(row=4, column=1, sticky="e")
    ttk.Button(buttons, text="Cancel", command=root.destroy).pack(side="left", padx=6)
    save_button = ttk.Button(buttons, text="Save graphic", command=save)
    save_button.pack(side="left")
    root.bind("<Escape>", lambda _: root.destroy())
    change_mode()
    root.deiconify()
    root.mainloop()
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
