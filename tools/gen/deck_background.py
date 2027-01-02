"""Deck-space gradient renderer and color stop editor for the Skate picker."""

import math
import tkinter as tk
from tkinter import colorchooser, ttk

from PIL import Image, ImageColor, ImageTk


DEFAULT_BG = "#17171B"
KINDS = ("Solid", "Linear", "Radial", "Angle", "Reflected", "Diamond")
PRESETS = {
    "Pink → Cyan": ("#FF299C", "#00F1FF"),
    "Red → Blue → Red → Green": ("#FF0000", "#0000FF", "#FF0000", "#00FF00"),
    "Sunset": ("#351170", "#EC227F", "#FF772F", "#FFE477"),
    "Lagoon": ("#041637", "#005C95", "#1ADBBD"),
    "Chrome": ("#111624", "#F8FBFF", "#50586B", "#BBC9D7", "#13151D"),
    "Black → White": ("#000000", "#FFFFFF"),
}


def evenly_spaced(colors):
    return [(round(i * 100 / (len(colors) - 1)), color) for i, color in enumerate(colors)]


def palette(stops):
    """256 RGB entries; extend the nearest stop outside the specified range."""
    colors = [(pos, ImageColor.getrgb(color)) for pos, color in stops]
    values = []
    index = 0
    for i in range(256):
        pos = i * 100 / 255
        while index + 2 < len(colors) and pos > colors[index + 1][0]:
            index += 1
        a, start = colors[index]
        b, end = colors[index + 1]
        f = min(1, max(0, (pos - a) / (b - a)))
        values.extend(round(x + (y - x) * f) for x, y in zip(start, end))
    return values


def gradient_field(size, kind, angle, scale, cx, cy):
    """Map deck pixel centers to color indices. A physical deck is 1 by 4."""
    w, h = size
    radians = math.radians(angle)
    c, s = math.cos(radians), math.sin(radians)
    xs = [(i + 0.5) / w - cx / 100 for i in range(w)]
    ys = [4 * ((j + 0.5) / h - cy / 100) for j in range(h)]
    span = abs(c) + 4 * abs(s)
    factor = 25500 / scale
    pixels = bytearray()
    for y in ys:
        if kind == "Angle":
            # One clockwise revolution, with the seam along the chosen angle.
            pixels.extend(int((math.atan2(y, x) - radians) % math.tau * 255 / math.tau + 0.5)
                          for x in xs)
            continue
        if kind == "Linear":
            row = (127.5 + (x * c + y * s) * factor / span for x in xs)
        elif kind == "Reflected":
            row = (abs(x * c + y * s) * 2 * factor / span for x in xs)
        elif kind == "Radial":
            row = (math.hypot(x, y) * factor / 2 for x in xs)
        elif kind == "Diamond":
            row = ((abs(x * c + y * s) + abs(y * c - x * s)) * factor / 2 for x in xs)
        else:
            raise ValueError(f"Unknown gradient type: {kind}")
        pixels.extend(0 if v <= 0 else 255 if v >= 255 else int(v + 0.5) for v in row)
    return Image.frombytes("P", size, bytes(pixels))


class BackgroundEditor(ttk.Frame):
    """The deck preview and export share one set of stops and geometry."""

    def __init__(self, parent, refresh):
        super().__init__(parent, padding=12)
        self.refresh = lambda: None
        self.kind = tk.StringVar(value="Solid")
        self.solid = DEFAULT_BG
        self.stops = evenly_spaced(PRESETS["Pink → Cyan"])
        self.selected = 0
        self.dragging = False
        self.cached_key = self.field = None
        self.columnconfigure(0, weight=1)

        line = ttk.Frame(self)
        line.grid(row=0, column=0, sticky="ew")
        ttk.Label(line, text="Type").pack(side="left")
        kinds = ttk.Combobox(line, textvariable=self.kind, values=KINDS, width=11, state="readonly")
        kinds.pack(side="left", padx=(6, 12))
        kinds.bind("<<ComboboxSelected>>", self.update_controls)
        self.preset = ttk.Combobox(line, values=tuple(PRESETS), width=24, state="readonly")
        self.preset.set("Gradient presets…")
        self.preset.pack(side="right", fill="x", expand=True)
        self.preset.bind("<<ComboboxSelected>>", self.apply_preset)

        self.bar = tk.Canvas(self, width=380, height=54, highlightthickness=0, cursor="hand2")
        self.bar.grid(row=1, column=0, sticky="ew", pady=(12, 0))
        self.bar.bind("<Configure>", self.draw_bar)
        self.bar.bind("<Button-1>", self.pick_stop)
        self.bar.bind("<B1-Motion>", self.move_stop)
        self.bar.bind("<Double-Button-1>", lambda _: self.choose())
        self.tip = ttk.Label(self)
        self.tip.grid(row=2, column=0, sticky="w")

        line = ttk.Frame(self)
        line.grid(row=3, column=0, sticky="ew", pady=(10, 6))
        self.swatch = tk.Label(line, width=3, relief="solid", borderwidth=1, cursor="hand2")
        self.swatch.pack(side="left")
        self.swatch.bind("<Button-1>", lambda _: self.choose())
        ttk.Button(line, text="Choose color…", command=self.choose).pack(side="left", padx=5)
        self.hex = tk.StringVar()
        entry = ttk.Entry(line, textvariable=self.hex, width=9)
        entry.pack(side="left")
        entry.bind("<Return>", self.apply_hex)
        entry.bind("<FocusOut>", self.apply_hex)
        self.position = ttk.Label(line)
        self.position.pack(side="right")

        self.options = ttk.Frame(self)
        self.options.grid(row=4, column=0, sticky="ew")
        self.options.columnconfigure(1, weight=1)
        buttons = ttk.Frame(self.options)
        buttons.grid(row=0, column=0, columnspan=2, sticky="ew", pady=(0, 5))
        self.add = ttk.Button(buttons, text="+ Color", command=self.add_color)
        self.remove = ttk.Button(buttons, text="Remove", command=self.remove_color)
        for button in (self.add, self.remove, ttk.Button(buttons, text="Space evenly", command=self.distribute),
                       ttk.Button(buttons, text="Reverse", command=self.reverse)):
            button.pack(side="left", expand=True, fill="x")
        self.sliders = []
        for i, (label, low, high, initial) in enumerate((
            ("Angle (°)", -180, 180, 90), ("Scale (%)", 5, 300, 100),
            ("Center X (%)", 0, 100, 50), ("Center Y (%)", 0, 100, 50),
        ), 1):
            ttk.Label(self.options, text=label).grid(row=i, column=0, sticky="sw", pady=4)
            slider = tk.Scale(self.options, from_=low, to=high, orient="horizontal", length=300,
                              command=lambda _: self.refresh())
            slider.set(initial)
            slider.grid(row=i, column=1, sticky="ew")
            self.sliders.append(slider)
        ttk.Button(self.options, text="Reset gradient position", command=self.reset_geometry).grid(
            row=5, column=0, columnspan=2, sticky="e", pady=(8, 0))
        self.update_controls()
        self.refresh = refresh

    def render(self, size):
        if self.kind.get() == "Solid":
            return Image.new("RGB", size, self.solid)
        key = (size, self.kind.get(), *(slider.get() for slider in self.sliders))
        if key != self.cached_key:
            self.field = gradient_field(*key)
            self.cached_key = key
        self.field.putpalette(palette(self.stops))
        return self.field.convert("RGB")

    def update_controls(self, event=None):
        kind = self.kind.get()
        if kind == "Solid":
            self.options.grid_remove()
            self.tip.configure(text="Pick a solid color or choose a gradient type above.")
        else:
            self.options.grid()
            self.tip.configure(text="Click to add a stop. Drag to move it. Double-click to edit.")
            self.sliders[0].configure(state="disabled" if kind == "Radial" else "normal")
            self.sliders[1].configure(state="disabled" if kind == "Angle" else "normal")
        self.changed()

    def changed(self):
        pos, color = self.stops[self.selected]
        solid = self.kind.get() == "Solid"
        if solid:
            color = self.solid
        self.swatch.configure(background=color)
        self.hex.set(color)
        self.position.configure(text="" if solid else f"Stop {self.selected + 1} of {len(self.stops)}  ·  {pos}%")
        self.remove.configure(state="disabled" if len(self.stops) == 2 else "normal")
        self.add.configure(state="disabled" if len(self.stops) == 101 else "normal")
        self.draw_bar()
        self.refresh()

    def draw_bar(self, event=None):
        bar = self.bar
        bar.delete("all")
        width = max(1, bar.winfo_width() - 20)
        if self.kind.get() == "Solid":
            bar.create_rectangle(10, 4, width + 10, 34, fill=self.solid, outline="#777777")
            return
        strip = Image.frombytes("P", (256, 1), bytes(range(256)))
        strip.putpalette(palette(self.stops))
        bar.photo = ImageTk.PhotoImage(strip.convert("RGB").resize((width, 30)))
        bar.create_image(10, 4, anchor="nw", image=bar.photo)
        for i, (pos, color) in enumerate(self.stops):
            x = 10 + width * pos / 100
            bar.create_polygon(x, 34, x - 6, 41, x - 6, 52, x + 6, 52, x + 6, 41, fill=color,
                               outline="#121212" if i == self.selected else "#888888",
                               width=2 if i == self.selected else 1)
            if i == self.selected:
                bar.create_polygon(x, 12, x - 5, 3, x + 5, 3, fill="white", outline="black")

    def event_position(self, event):
        return min(100, max(0, round((event.x - 10) * 100 / max(1, self.bar.winfo_width() - 20))))

    def pick_stop(self, event):
        self.dragging = False
        if self.kind.get() == "Solid":
            return
        pos = self.event_position(event)
        i = min(range(len(self.stops)), key=lambda n: abs(self.stops[n][0] - pos))
        if abs(self.stops[i][0] - pos) > 1:
            # Insert the interpolated color so adding a handle alone doesn't change the artwork.
            start = 3 * round(pos * 255 / 100)
            color = "#" + bytes(palette(self.stops)[start:start + 3]).hex().upper()
            self.insert(pos, color)
        else:
            self.selected = i
            self.changed()
        self.dragging = True

    def move_stop(self, event):
        if not self.dragging:
            return
        i = self.selected
        low = self.stops[i - 1][0] + 1 if i else 0
        high = self.stops[i + 1][0] - 1 if i + 1 < len(self.stops) else 100
        pos = min(high, max(low, self.event_position(event)))
        if pos != self.stops[i][0]:
            self.stops[i] = (pos, self.stops[i][1])
            self.changed()

    def insert(self, pos, color):
        self.stops.append((pos, color))
        self.stops.sort()
        self.selected = self.stops.index((pos, color))
        self.changed()

    def add_color(self):
        occupied = [p for p, _ in self.stops]
        empty = [p for p in range(101) if p not in occupied]
        if empty:
            pos = max(empty, key=lambda p: min(abs(p - q) for q in occupied))
            color = colorchooser.askcolor(color=self.swatch.cget("background"), parent=self, title="Add gradient color")[1]
            if color:
                self.insert(pos, color.upper())

    def remove_color(self):
        if len(self.stops) > 2:
            self.stops.pop(self.selected)
            self.selected = min(self.selected, len(self.stops) - 1)
            self.changed()

    def set_color(self, color):
        if self.kind.get() == "Solid":
            self.solid = color
        else:
            self.stops[self.selected] = (self.stops[self.selected][0], color)
        self.changed()

    def choose(self):
        color = colorchooser.askcolor(color=self.swatch.cget("background"), parent=self, title="Deck color")[1]
        if color:
            self.set_color(color.upper())

    def apply_hex(self, event=None):
        value = self.hex.get().strip().lstrip("#")
        if len(value) == 6 and all(c in "0123456789abcdefABCDEF" for c in value):
            if "#" + value.upper() != self.swatch.cget("background"):
                self.set_color("#" + value.upper())
            return True
        self.bell()
        self.changed()
        return False

    def distribute(self):
        self.stops = evenly_spaced([color for _, color in self.stops])
        self.changed()

    def reverse(self):
        self.stops = [(100 - pos, color) for pos, color in reversed(self.stops)]
        self.selected = len(self.stops) - 1 - self.selected
        self.changed()

    def reset_geometry(self):
        for slider, value in zip(self.sliders, (90, 100, 50, 50)):
            slider.set(value)
        self.refresh()

    def apply_preset(self, event):
        self.stops = evenly_spaced(PRESETS[self.preset.get()])
        self.preset.set("Gradient presets…")
        self.selected = 0
        if self.kind.get() == "Solid":
            self.kind.set("Linear")
        self.update_controls()
