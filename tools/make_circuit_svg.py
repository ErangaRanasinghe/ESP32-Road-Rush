#!/usr/bin/env python3
"""Generates docs/circuit.svg - wiring diagram for Road Rush."""
W, H = 1200, 1000
out = []
def a(s): out.append(s)

RED, BLUE, BLK, GRN, GRY = "#c0392b", "#1f5fa8", "#222", "#1e8449", "#666"

def line(x1, y1, x2, y2, c=BLUE, w=2):
    a(f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{c}" stroke-width="{w}"/>')
def poly(pts, c=BLUE, w=2):
    p = " ".join(f"{x},{y}" for x, y in pts)
    a(f'<polyline points="{p}" fill="none" stroke="{c}" stroke-width="{w}"/>')
def text(x, y, s, size=14, anchor="start", c=BLK, weight="normal"):
    a(f'<text x="{x}" y="{y}" font-family="Arial, Helvetica, sans-serif" font-size="{size}" '
      f'text-anchor="{anchor}" fill="{c}" font-weight="{weight}">{s}</text>')
def box(x, y, w, h, title, sub=None, fill="#f4f6f8"):
    a(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="6" fill="{fill}" stroke="{BLK}" stroke-width="2"/>')
    text(x + w / 2, y + 22, title, 15, "middle", weight="bold")
    if sub: text(x + w / 2, y + 40, sub, 12, "middle", GRY)
def dot(x, y, c=BLK):
    a(f'<circle cx="{x}" cy="{y}" r="4" fill="{c}"/>')
def pin(x, y, label, side):
    a(f'<circle cx="{x}" cy="{y}" r="3.5" fill="#fff" stroke="{BLK}" stroke-width="1.5"/>')
    if side == "right": text(x - 10, y + 5, label, 13, "end")
    else:               text(x + 10, y + 5, label, 13, "start")
def gnd(x, y):
    line(x, y, x, y + 12, BLK)
    line(x - 10, y + 12, x + 10, y + 12, BLK); line(x - 6, y + 16, x + 6, y + 16, BLK); line(x - 2, y + 20, x + 2, y + 20, BLK)
def v33(x, y):
    line(x - 10, y, x + 10, y, RED); text(x, y - 6, "3V3", 12, "middle", RED)
def resistor(x, y1, y2, label):
    # vertical zig-zag between y1 (bottom) and y2 (top)
    mid1, mid2 = y1 - 10, y2 + 10
    pts = [(x, y1), (x, mid1)]
    n = 6; step = (mid1 - mid2) / n
    for i in range(n):
        pts.append((x + (7 if i % 2 == 0 else -7), mid1 - step * (i + 0.5)))
    pts += [(x, mid2), (x, y2)]
    poly(pts, BLK)
    text(x - 14, (y1 + y2) / 2 + 4, label, 12, "end")
def button(x1, x2, y, label):
    # push button between x1 and x2 on a horizontal wire
    cx = (x1 + x2) / 2
    line(x1, y, cx - 18, y, BLK); line(cx + 18, y, x2, y, BLK)
    a(f'<circle cx="{cx-18}" cy="{y}" r="3" fill="#fff" stroke="{BLK}" stroke-width="1.5"/>')
    a(f'<circle cx="{cx+18}" cy="{y}" r="3" fill="#fff" stroke="{BLK}" stroke-width="1.5"/>')
    line(cx - 20, y - 10, cx + 20, y - 10, BLK); line(cx, y - 10, cx, y - 20, BLK); line(cx - 6, y - 20, cx + 6, y - 20, BLK)
    text(cx, y + 22, label, 12, "middle")

a(f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">')
a(f'<rect width="{W}" height="{H}" fill="#ffffff"/>')
text(40, 34, "ROAD RUSH - wiring diagram", 22, weight="bold")
text(40, 56, "ESP32 DevKit V1  +  ST7920 128x64 LCD (serial mode)  +  4-button array", 14, c=GRY)

# --- blocks ---
ESP_X, ESP_R = 80, 300
box(ESP_X, 120, ESP_R - ESP_X, 820, "ESP32", "DOIT DevKit V1")
LCD_L, LCD_X2 = 900, 1110
box(LCD_L, 105, LCD_X2 - LCD_L, 455, "LCD 12864", "ST7920, 128x64")
box(380, 70, 160, 50, "5V SUPPLY", "USB / regulator", "#fdf2e9")
box(560, 458, 180, 80, "BACKLIGHT SWITCH", "optional, powered from 5V", "#fdf2e9")
text(650, 528, "EN = GPIO27", 12, "middle", GRY)

# --- ESP32 pins (right edge) ---
esp = {"5V / VIN": 185, "GPIO13": 290, "GPIO15": 330, "GPIO14": 370, "GPIO2": 450, "GPIO27": 510,
       "GPIO39 (VN)": 600, "GPIO34": 670, "GPIO35": 740, "GPIO32": 810, "3V3": 870, "GND": 910}
for k, y in esp.items(): pin(ESP_R, y, k, "right")

# --- LCD pins (left edge) ---
lcd = {"1  VSS": 170, "2  VDD": 210, "3  V0": 250, "4  RS (CS)": 290, "5  R/W (SID)": 330,
       "6  E (SCLK)": 370, "15 PSB": 410, "17 RST": 450, "19 BLA (A)": 490, "20 BLK (K)": 530}
for k, y in lcd.items(): pin(LCD_L, y, k, "left")

# --- power: 5V straight to ESP VIN and LCD VDD ---
poly([(420, 120), (420, 185), (ESP_R, 185)], RED)
poly([(540, 95), (820, 95), (820, 210), (LCD_L, 210)], RED)
text(860, 203, "5V", 12, "middle", RED)

# --- LCD signals ---
for (y, net) in [(290, "CS"), (330, "SID (data)"), (370, "SCLK (clock)"), (450, "RST")]:
    line(ESP_R, y, LCD_L, y)
    text(600, y - 6, net, 12, "middle", BLUE)

# --- backlight ---
line(ESP_R, 510, 560, 510); text(430, 503, "EN", 12, "middle", BLUE)
line(740, 490, LCD_L, 490, RED); text(820, 483, "backlight +", 12, "middle", RED)

# --- grounds on the LCD ---
for y in (170, 410, 530):
    line(LCD_L, y, 862, y, BLK); gnd(862, y)
line(LCD_L, 250, 880, 250, GRY, 1.5)
text(875, 254, "contrast set on module", 11, "end", GRY)

# --- ESP 3V3 / GND ---
line(ESP_R, 870, 340, 870, RED); v33(350, 870)
line(ESP_R, 910, 340, 910, BLK); gnd(340, 910)

# --- 4-button array with pull-ups ---
a(f'<rect x="440" y="543" width="370" height="305" rx="8" fill="none" stroke="#999" stroke-dasharray="6 4"/>')
text(800, 566, "4-button array", 12, "end", GRY)
for (y, name) in [(600, "BTN1  left / menu up"), (670, "BTN2  menu down / back"),
                  (740, "BTN3  select / pause"), (810, "BTN4  right / menu down")]:
    nx = 470
    line(ESP_R, y, nx, y); dot(nx, y)
    resistor(nx, y, y - 38, "10k")
    v33(nx, y - 38)
    button(nx, 600, y, "")
    line(600, y, 620, y, BLK); gnd(620, y)
    text(645, y + 5, name, 12.5)

# --- notes ---
nx, ny = 830, 600
a(f'<rect x="{nx}" y="{ny}" width="340" height="330" rx="6" fill="#fbfbfb" stroke="#bbb"/>')
text(nx + 14, ny + 26, "Notes", 15, weight="bold")
notes = [
  "LCD in serial (SPI) mode: PSB to GND;",
  "DB0-DB7 (7-14), NC (16), VOUT (18) unused.",
  "LCD VDD and BLA run from 5V.",
  "No backlight switch? Wire BLA straight",
  "to 5V and set PIN_BACKLIGHT = -1.",
  "GPIO39/34/35 are input-only with no",
  "internal pull-ups: fit 10k to 3V3, button",
  "to GND (pressed = LOW). GPIO32 also",
  "uses its internal pull-up.",
  "GPIO2/GPIO15 are boot strapping pins:",
  "if uploads fail, check the LCD module",
  "does not hold RST (GPIO2) high at boot.",
  "ESP32 logic is 3.3V; add a level shifter",
  "on CS/SID/SCLK if the screen is garbled.",
]
for i, s_ in enumerate(notes):
    text(nx + 14, ny + 50 + i * 19.5, s_, 12.5)

# legend
ly = 985
for i, (c, s_) in enumerate([(RED, "power"), (BLUE, "signal"), (BLK, "ground / passive")]):
    line(80 + i * 160, ly - 4, 110 + i * 160, ly - 4, c, 3); text(118 + i * 160, ly, s_, 12)

a("</svg>")
open("docs/circuit.svg", "w").write("\n".join(out))
print("docs/circuit.svg written")
