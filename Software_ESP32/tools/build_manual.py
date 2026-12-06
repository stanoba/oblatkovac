"""Builds the two-page A4 user guide in English and Slovak (docs/oblatkovac-guide-en.pdf, -sk.pdf).

The pages are HTML with inline SVG drawings, printed to PDF by the installed Google Chrome:
    python tools/build_manual.py
The dashboard pictures (docs/img/manual/hero-*.jpg) are crops of the README screenshots in each language.
"""
import html
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DOCS = os.path.join(ROOT, "docs")
IMGS = os.path.join(DOCS, "img", "manual")
CHROME = r"C:\Program Files\Google\Chrome\Application\chrome.exe"

T = {
    "en": {
        "lang": "en", "title": "Oblátkovač – quick guide", "subtitle": "Wafer maker controller · firmware 0.4",
        "front": "Front panel", "back": "Back panel",
        "f1": "Display", "f1d": "Explained below.",
        "f2": "Status LED", "f2d": "Machine state, see the colours on page 2.",
        "f3": "Start / Stop", "f3d": "Small button under the LED. Press once to start heating, again to stop.",
        "f4": "Knob", "f4d": "Short press: edit temperature → time → done (the value blinks). Turn: change it. "
                             "Hold 3 s: show the web address. Hold 10 s: reset the counters.",
        "b1": "Power inlet (mains cable)", "b2": "Fuse 4 A, in the drawer between the inlet and the switch",
        "b3": "Main power switch", "b4": "Outlet for the wafer iron (heater)",
        "b5": "Thermometer (cinch)", "b6": "Lid sensor (3.5 mm jack)",
        "steps": "Baking", "s": [
            ("Switch on", "Main switch at the back. The display shows <i>Connecting…</i> for up to 3 s."),
            ("Set", "Temperature and bake time with the knob or on the web (default 134 °C, 30 s)."),
            ("Start", "Press <b>Start / Stop</b>. The plates heat up, LED <span class=red>red</span>."),
            ("Ready", "<b>Two short beeps</b>, LED <span class=green>green</span>: the plates are hot."),
            ("Pour", "Open the lid, pour the batter, close the lid. The countdown starts, LED <span class=yellow>yellow</span>."),
            ("Done", "<b>One long beep</b>, LED <span class=green>green blinking</span>. Open the lid and take the wafer out; "
                     "the counter goes up. Pour the next one."),
            ("Stop", "Press <b>Start / Stop</b>. The heater switches off at once."),
        ],
        "tip": "Opening the lid during the countdown resets it; it starts again when the lid closes. Raising the temperature while baking does not restart preheating.",
        "screens": "Display", "di": [
            "Measured plate temperature (thermometer icon).",
            "Set temperature. Blinks while you change it with the knob.",
            "Flame: the heater is on right now. It switches on and off to hold the temperature.",
            "Clock: bake time. While baking the seconds left, after the end <b>+N s</b> over time. Blinks while edited.",
            "Wafers baked since the last reset.",
        ],
        "sc": [("ip", "Web address (hold the knob 3 s). On the setup network 192.168.4.1, while connecting <i>No IP</i>."),
               ("sensor", "Thermometer unplugged or faulty. The triangle blinks, the heater is off."),
               ("offline", "No connection to the Wi-Fi board. Heater off; press Start again once it is back.")],
        "p2": "Signals and web", "led": "Status LED", "leds": [
            ("#9ca3af", True, "Emergency shutdown: auto-off stopped the run (60 s, white)"),
            ("#dc2626", True, "Fault: thermometer or connection between the boards"),
            ("#16a34a", True, "Wafer done, overtime running"),
            ("#eab308", False, "Baking (countdown)"),
            ("#16a34a", False, "Ready, plates hot"),
            ("#dc2626", False, "Heating up"),
            ("#9333ea", True, "Not started, Wi-Fi setup network on"),
            ("#2563eb", True, "Not started, connecting to Wi-Fi"),
            ("#2563eb", False, "Not started (idle)"),
        ], "blink": "blinking",
        "beep": "Buzzer", "beeps": [
            ("ss", "Temperature reached"), ("L", "Bake time over"), ("sssss", "Overheating: plates 10 °C above the maximum"),
            ("ssss", "Thermometer fault, e.g. unplugged"), ("ssL", "Connection to the Wi-Fi board lost while running"), ("LLL", "Emergency shutdown: auto-off stopped the run"),
        ], "beepnote": "A fault beeps once and again only after it has been gone for 10 s.",
        "web": "Web interface", "w": [
            ("First setup", "No Wi-Fi saved: join the open network <b>Oblatkovac-Setup-XXXX</b>. The setup page opens "
                            "(or go to <b>192.168.4.1</b>). Choose your network, enter the password, save. The device restarts."),
            ("Open", "In a browser on the same network: <b>http://oblatkovac-xxxx.local</b> (XXXX: last characters of the "
                     "setup network name) or the IP address (hold the knob for 3 s)."),
            ("Dashboard", "Thermometer, bake timer, temperature and time, two preset buttons. A preset or −/+ only "
                          "prepares the value: confirm it with <b>Save</b>. <b>Start / Stop</b> as on the device. The arrow button at the top "
                          "zeroes the counters and statistics (tap twice); the graph stays. Everything is kept over a power cut."),
            ("Settings", "Temperature range, presets, heater power, auto-off, lid sensor direction, login, time, "
                         "firmware update, Wi-Fi and restart."),
            ("Data export", "The download icon at the temperature chart saves statistics, settings, events and temperature history as a JSON file for analysis."),
        ],
        "safety": "Safety", "sf": [
            "The heater switches off at once on Stop, a thermometer fault, a lost connection between the boards and "
            "at 10 °C above the maximum temperature.",
            "Without lid movement for 30 minutes the run stops by itself (Settings: Auto-off), with three long beeps and a white blinking LED.",
            "The plates are hot. Do not leave the running wafer maker unattended. Unplug it before opening the box.",
        ],
        "hero": "Dashboard in the browser",
    },
    "sk": {
        "lang": "sk", "title": "Oblátkovač – stručný návod", "subtitle": "Ovládač oblátkovača · firmvér 0.4",
        "front": "Predný panel", "back": "Zadný panel",
        "f1": "Displej", "f1d": "Vysvetlenie nižšie.",
        "f2": "Stavová LED", "f2d": "Stav stroja, farby nájdeš na 2. strane.",
        "f3": "Štart / Stop", "f3d": "Malé tlačidlo pod LED. Raz stlač pre spustenie ohrevu, znova pre zastavenie.",
        "f4": "Gombík", "f4d": "Krátke stlačenie: úprava teploty → času → koniec (hodnota bliká). Otočenie: zmena. "
                               "Podržanie 3 s: webová adresa. Podržanie 10 s: reset počítadiel.",
        "b1": "Napájanie (sieťový kábel)", "b2": "Poistka 4 A, v šuplíku medzi napájaním a vypínačom",
        "b3": "Hlavný vypínač", "b4": "Zásuvka pre oblátkovačku (ohrev)",
        "b5": "Teplomer (cinch)", "b6": "Snímač veka (jack 3,5 mm)",
        "steps": "Pečenie", "s": [
            ("Zapni", "Hlavný vypínač vzadu. Displej ukazuje <i>Connecting…</i> najviac 3 s."),
            ("Nastav", "Teplotu a čas pečenia gombíkom alebo na webe (predvolené 134 °C, 30 s)."),
            ("Spusti", "Stlač <b>Štart / Stop</b>. Platne sa ohrievajú, LED <span class=red>červená</span>."),
            ("Pripravené", "<b>Dve krátke pípnutia</b>, LED <span class=green>zelená</span>: platne sú nahriate."),
            ("Nalej", "Otvor veko, nalej cesto, zatvor veko. Spustí sa odpočet, LED <span class=yellow>žltá</span>."),
            ("Hotovo", "<b>Jedno dlhé pípnutie</b>, LED <span class=green>zelená bliká</span>. Otvor veko a vyber oblátku, "
                       "počítadlo pribudne. Nalej ďalšiu."),
            ("Zastav", "Stlač <b>Štart / Stop</b>. Ohrev sa hneď vypne."),
        ],
        "tip": "Otvorenie veka počas odpočtu ho vynuluje, znova sa spustí po zatvorení veka. Zvýšenie teploty počas pečenia nespustí predohrev znova.",
        "screens": "Displej", "di": [
            "Nameraná teplota platní (ikona teplomera).",
            "Nastavená teplota. Bliká, keď ju meníš gombíkom.",
            "Plameň: ohrev je práve zapnutý. Pri udržiavaní teploty sa zapína a vypína.",
            "Hodiny: čas pečenia. Počas pečenia zostávajúce sekundy, po skončení <b>+N s</b> navyše. Bliká pri úprave.",
            "Počet upečených oblátok od posledného resetu.",
        ],
        "sc": [("ip", "Webová adresa (podrž gombík 3 s). V nastavovacej sieti 192.168.4.1, pri pripájaní <i>No IP</i>."),
               ("sensor", "Teplomer odpojený alebo chybný. Trojuholník bliká, ohrev je vypnutý."),
               ("offline", "Bez spojenia s Wi-Fi doskou. Ohrev vypnutý, po obnovení znova stlač Štart.")],
        "p2": "Signály a web", "led": "Stavová LED", "leds": [
            ("#9ca3af", True, "Núdzové vypnutie: automatické vypnutie zastavilo beh (60 s, biela)"),
            ("#dc2626", True, "Porucha: teplomer alebo spojenie medzi doskami"),
            ("#16a34a", True, "Oblátka hotová, beží čas navyše"),
            ("#eab308", False, "Pečie sa (odpočet)"),
            ("#16a34a", False, "Pripravené, platne nahriate"),
            ("#dc2626", False, "Nahrieva sa"),
            ("#9333ea", True, "Nespustené, zapnutá nastavovacia Wi-Fi sieť"),
            ("#2563eb", True, "Nespustené, pripája sa k Wi-Fi"),
            ("#2563eb", False, "Nespustené (pokoj)"),
        ], "blink": "bliká",
        "beep": "Bzučiak", "beeps": [
            ("ss", "Teplota dosiahnutá"), ("L", "Čas pečenia uplynul"), ("sssss", "Prehriatie: platne 10 °C nad maximom"),
            ("ssss", "Porucha teplomera, napr. odpojený"), ("ssL", "Strata spojenia s Wi-Fi doskou počas behu"), ("LLL", "Núdzové vypnutie: automatické vypnutie zastavilo beh"),
        ], "beepnote": "Porucha pípne raz a znova až vtedy, keď 10 s netrvala.",
        "web": "Webové rozhranie", "w": [
            ("Prvé nastavenie", "Bez uloženej Wi-Fi: pripoj sa k otvorenej sieti <b>Oblatkovac-Setup-XXXX</b>. Otvorí sa "
                                "nastavovacia stránka (alebo choď na <b>192.168.4.1</b>). Vyber svoju sieť, zadaj heslo, ulož. "
                                "Zariadenie sa reštartuje."),
            ("Otvorenie", "V prehliadači v tej istej sieti: <b>http://oblatkovac-xxxx.local</b> (XXXX: koniec názvu "
                          "nastavovacej siete) alebo IP adresa (podrž gombík 3 s)."),
            ("Prehľad", "Teplomer, časovač, teplota a čas, dve tlačidlá predvolieb. Predvoľba alebo −/+ hodnotu len "
                        "pripraví: potvrď ju tlačidlom <b>Uložiť</b>. <b>Štart / Stop</b> ako na zariadení. Tlačidlo so šípkou hore "
                        "vynuluje počítadlá a štatistiky (stlač dvakrát), graf ostane. Všetko sa uchová aj pri výpadku napätia."),
            ("Nastavenia", "Rozsah teplôt, predvoľby, výkon ohrevu, automatické vypnutie, smer snímača veka, "
                           "prihlásenie, čas, aktualizácia firmvéru, Wi-Fi a reštart."),
            ("Export dát", "Ikona sťahovania pri grafe teploty uloží štatistiky, nastavenia, udalosti a históriu teploty ako súbor JSON na analýzu."),
        ],
        "safety": "Bezpečnosť", "sf": [
            "Ohrev sa hneď vypne pri Stop, poruche teplomera, strate spojenia medzi doskami a pri 10 °C nad "
            "maximálnou teplotou.",
            "Ak sa 30 minút nepohne veko, beh sa sám zastaví (Nastavenia: Automatické vypnutie), s tromi dlhými pípnutiami a bielou blikajúcou LED.",
            "Platne sú horúce. Spustený oblátkovač nenechávaj bez dozoru. Pred otvorením krabičky ho odpoj zo siete.",
        ],
        "hero": "Prehľad v prehliadači",
    },
}

CSS = """
@page{size:A4;margin:0}
*{box-sizing:border-box}
body{margin:0;font:9.6pt/1.38 'Segoe UI',Roboto,Arial,sans-serif;color:#0f172a;-webkit-print-color-adjust:exact;print-color-adjust:exact}
.page{width:210mm;height:297mm;padding:11mm 13mm 9mm;position:relative;overflow:hidden;page-break-after:always;display:flex;flex-direction:column;gap:3.2mm}
.page:last-child{page-break-after:auto}
header{display:flex;align-items:center;gap:4mm;border-bottom:.6mm solid #171c61;padding-bottom:3mm}
header svg{width:15mm;height:15mm}
header h1{margin:0;font-size:20pt;color:#171c61;letter-spacing:.2pt}
header .sub{color:#64748b;font-size:9pt;margin-left:auto;text-align:right}
h2{margin:0 0 1.8mm;font-size:12pt;color:#0e7490;text-transform:uppercase;letter-spacing:.6pt}
.row{display:grid;grid-template-columns:1fr 1fr;gap:6mm}
.box{border:.3mm solid #cbd5e1;border-radius:3mm;padding:3.2mm 3.6mm;background:#fff}
.panel{width:80%;display:block;margin:0 auto}
ol.legend{margin:1.6mm 0 0;padding:0;list-style:none;display:grid;gap:1.1mm}
ol.legend li{display:grid;grid-template-columns:6mm 1fr;gap:1.5mm;align-items:start}
.n{display:inline-flex;width:5mm;height:5mm;border-radius:50%;background:#171c61;color:#fff;font-weight:700;font-size:8pt;align-items:center;justify-content:center}
.n.b{background:#0e7490}
.steps{display:grid;grid-template-columns:repeat(4,1fr);gap:2mm}
.step{border:.3mm solid #cbd5e1;border-radius:3mm;padding:2.2mm 2.4mm;background:#f8fafc}
.step .k{display:flex;align-items:center;gap:1.6mm;font-weight:700;color:#171c61;font-size:10pt;margin-bottom:1mm}
.step p{margin:0;font-size:8.3pt;line-height:1.32}
.tip{font-size:8.6pt;color:#475569;border:.3mm dashed #cbd5e1;border-radius:3mm;padding:2.6mm 2.4mm;display:flex;align-items:center}
.red{color:#dc2626;font-weight:700}.green{color:#15803d;font-weight:700}.yellow{color:#a16207;font-weight:700}
.disp{display:grid;grid-template-columns:44% 1fr;gap:5mm;align-items:center}
.disp .panel{width:100%}
.disp ol.legend{margin:0;gap:1.6mm}
.others{display:grid;grid-template-columns:repeat(3,1fr);gap:4mm;margin-top:2.6mm;padding-top:2.6mm;border-top:.2mm solid #e2e8f0}
.others div{display:grid;grid-template-columns:24mm 1fr;gap:2mm;align-items:center;font-size:8pt;color:#334155;line-height:1.3}
.others img{width:24mm;display:block;border-radius:1mm;border:.6mm solid #4b5563}

table{border-collapse:collapse;width:100%}
td{padding:1.2mm 1mm;border-bottom:.2mm solid #e2e8f0;vertical-align:middle;font-size:9pt}
tr:last-child td{border-bottom:0}
.dot{width:4.6mm;height:4.6mm;border-radius:50%;display:inline-block}
.dot.blink{box-shadow:0 0 0 .7mm #fff,0 0 0 1.1mm currentColor}
.bl{color:#64748b;font-size:8pt;white-space:nowrap}
.rh{display:flex;gap:1.2mm;align-items:center}
.rh i{display:block;height:3.2mm;border-radius:1.6mm;background:#171c61}
.rh i.s{width:3.2mm}.rh i.L{width:14mm}
.note{font-size:8.4pt;color:#475569;margin-top:1.6mm}
.hero{width:100%;display:block;border-radius:2mm;border:.3mm solid #e2e8f0}
.cap{font-size:8.2pt;color:#64748b;margin-top:1mm}
dl{margin:0;display:grid;grid-template-columns:27mm 1fr;gap:2mm 3mm}
dt{font-weight:700;color:#171c61}
dd{margin:0}
ul.sf{margin:0;padding-left:5mm;display:grid;gap:1.2mm}
.safety{border-color:#fca5a5;background:#fef2f2}
.safety h2{color:#b91c1c}
footer{margin-top:auto;font-size:7.6pt;color:#94a3b8;display:flex;justify-content:space-between}
"""


def img(name):
    return "file:///" + os.path.join(IMGS, name).replace("\\", "/")


def display_svg():
    """The normal OLED screen (128 x 64, drawn 1.906x) with callouts to its fields."""
    k = 244 / 128

    def at(px, py):
        return 28 + px * k, 16 + py * k
    pts = [((150, 6), at(64, 2.5)), ((172, 152), at(75.6, 41.5)), ((290, 62), at(127, 36)),
           ((10, 128), at(10, 52)), ((290, 140), at(125.5, 56))]
    marks = "".join(callout(cx, cy, round(tx, 1), round(ty, 1), i + 1) for i, ((cx, cy), (tx, ty)) in enumerate(pts))
    return f"""<svg class="panel" viewBox="0 -2 300 162" xmlns="http://www.w3.org/2000/svg" font-family="Segoe UI,Arial">
<rect x="24" y="12" width="252" height="130" rx="4" fill="#000" stroke="#4b5563" stroke-width="3"/>
<image href="{img('oled-normal.png')}" x="28" y="16" width="244" height="122"/>{marks}</svg>"""


def front_svg(t):
    """Front panel: display, LED, start/stop plunger under it, knob; numbered callouts."""
    return f"""<svg class="panel" viewBox="0 -6 300 168" xmlns="http://www.w3.org/2000/svg" font-family="Segoe UI,Arial">
<rect x="6" y="18" width="288" height="118" rx="10" fill="#1f2937"/>
<rect x="12" y="24" width="276" height="106" rx="7" fill="#111827"/>
<rect x="38" y="52" width="100" height="52" rx="3" fill="#000" stroke="#475569" stroke-width="1"/>
<image href="{img('oled-normal.png')}" x="40" y="54" width="96" height="48"/>
<circle cx="170" cy="66" r="5" fill="#2563eb"/><circle cx="170" cy="66" r="9" fill="#2563eb" opacity=".25"/>
<rect x="166.5" y="84" width="7" height="7" rx="1.5" fill="#6b7280" stroke="#9ca3af" stroke-width=".8"/>
<circle cx="232" cy="78" r="22" fill="#0b0f19" stroke="#4b5563" stroke-width="1.5"/>
<circle cx="232" cy="78" r="15" fill="#374151"/><line x1="232" y1="66" x2="232" y2="72" stroke="#e5e7eb" stroke-width="2" stroke-linecap="round"/>
<path d="M205 50 a33 33 0 0 1 54 0" fill="none" stroke="#0e7490" stroke-width="1.6" marker-end="url(#ar)"/>
<defs><marker id="ar" viewBox="0 0 10 10" refX="6" refY="5" markerWidth="5" markerHeight="5" orient="auto"><path d="M0 0L10 5L0 10z" fill="#0e7490"/></marker></defs>
{callout(88, 1, 88, 52, 1)}{callout(170, 1, 170, 57, 2)}{callout(150, 153, 168, 92, 3)}{callout(276, 1, 248, 60, 4)}
</svg>"""


def callout(x, y, tx, ty, n, color="#171c61"):
    return (f'<line x1="{x}" y1="{y}" x2="{tx}" y2="{ty}" stroke="{color}" stroke-width="1"/>'
            f'<circle cx="{x}" cy="{y}" r="7" fill="{color}"/>'
            f'<text x="{x}" y="{y + 3.4}" text-anchor="middle" font-size="9.5" font-weight="700" fill="#fff">{n}</text>')


def back_svg(t):
    """Back panel as on the photo: outlet (left), inlet with fuse and red switch (right), jack and cinch below."""
    c = "#0e7490"
    return f"""<svg class="panel" viewBox="0 -6 300 168" xmlns="http://www.w3.org/2000/svg" font-family="Segoe UI,Arial">
<rect x="6" y="18" width="288" height="118" rx="10" fill="#1f2937"/>
<rect x="12" y="24" width="276" height="106" rx="7" fill="#111827"/>
<rect x="36" y="38" width="70" height="44" rx="4" fill="#0b0f19" stroke="#6b7280"/>
<path d="M48 48h46l-6 26H54z" fill="#1f2937" stroke="#9ca3af"/>
<rect x="60" y="56" width="4" height="9" fill="#d1d5db"/><rect x="70" y="56" width="4" height="9" fill="#d1d5db"/><rect x="80" y="56" width="4" height="9" fill="#d1d5db"/>
<rect x="176" y="34" width="64" height="88" rx="4" fill="#0b0f19" stroke="#6b7280"/>
<path d="M186 42h44l-6 24h-32z" fill="#1f2937" stroke="#9ca3af"/>
<rect x="190" y="72" width="36" height="8" rx="1" fill="#374151"/>
<rect x="192" y="88" width="32" height="26" rx="3" fill="#dc2626"/><text x="201" y="105" font-size="11" fill="#fff" font-weight="700">I</text><circle cx="215" cy="101" r="4" fill="none" stroke="#fff" stroke-width="1.4"/>
<circle cx="58" cy="108" r="8" fill="#b8860b"/><circle cx="58" cy="108" r="3.4" fill="#111"/>
<circle cx="92" cy="108" r="10" fill="#c9a227"/><circle cx="92" cy="108" r="7" fill="#dc2626"/><circle cx="92" cy="108" r="2.6" fill="#111"/>
{callout(208, 1, 208, 34, 1, c)}{callout(264, 153, 226, 76, 2, c)}{callout(208, 153, 208, 114, 3, c)}{callout(71, 1, 71, 38, 4, c)}{callout(122, 153, 98, 114, 5, c)}{callout(30, 153, 54, 114, 6, c)}
</svg>"""


def logo():
    with open(os.path.join(ROOT, "web", "favicon.svg"), encoding="utf-8") as f:
        return f.read()


def rhythm(code):
    return '<span class="rh">' + "".join(f'<i class="{c}"></i>' for c in code) + "</span>"


def page(t, n, title_extra, body):
    return f"""<section class="page">
<header>{logo()}<h1>{html.escape(t['title'])}</h1><div class="sub">{html.escape(t['subtitle'])}<br>{title_extra}</div></header>
{body}
<footer><span>github.com/stanoba/oblatkovac</span><span>{n} / 2</span></footer>
</section>"""


def build(lang):
    t = T[lang]
    hero = "file:///" + os.path.join(IMGS, f"hero-{lang}.jpg").replace("\\", "/")
    legend_f = "".join(f'<li><span class="n">{i}</span><span><b>{t["f%d" % i]}</b> – {t["f%dd" % i]}</span></li>' for i in range(1, 5))
    legend_b = "".join(f'<li><span class="n b">{i}</span><span>{t["b%d" % i]}</span></li>' for i in range(1, 7))
    steps = "".join(f'<div class="step"><div class="k"><span class="n">{i + 1}</span>{k}</div><p>{v}</p></div>'
                    for i, (k, v) in enumerate(t["s"]))
    di = "".join(f'<li><span class="n">{i + 1}</span><span>{d}</span></li>' for i, d in enumerate(t["di"]))
    others = "".join(f'<div><img src="{img("oled-" + n + ".png")}"><span>{d}</span></div>' for n, d in t["sc"])
    p1 = f"""
<div class="row"><div class="box"><h2>{t['front']}</h2>{front_svg(t)}<ol class="legend">{legend_f}</ol></div>
<div class="box"><h2>{t['back']}</h2>{back_svg(t)}<ol class="legend">{legend_b}</ol></div></div>
<div class="box"><h2>{t['steps']}</h2><div class="steps">{steps}<div class="tip">{t['tip']}</div></div></div>
<div class="box"><h2>{t['screens']}</h2><div class="disp">{display_svg()}<ol class="legend">{di}</ol></div>
<div class="others">{others}</div></div>"""
    leds = "".join(f'<tr><td style="width:9mm"><span class="dot{" blink" if b else ""}" style="background:{c};color:{c}"></span></td>'
                   f'<td>{html.escape(d)}</td><td class="bl">{t["blink"] if b else ""}</td></tr>' for c, b, d in t["leds"])
    beeps = "".join(f'<tr><td style="width:30mm">{rhythm(c)}</td><td>{html.escape(d)}</td></tr>' for c, d in t["beeps"])
    web = "".join(f"<dt>{k}</dt><dd>{v}</dd>" for k, v in t["w"])
    sf = "".join(f"<li>{html.escape(s)}</li>" for s in t["sf"])
    p2 = f"""
<div class="row"><div class="box"><h2>{t['led']}</h2><table>{leds}</table></div>
<div class="box"><h2>{t['beep']}</h2><table>{beeps}</table><div class="note">{t['beepnote']}</div></div></div>
<div class="box"><h2>{t['web']}</h2><img class="hero" src="{hero}"><div class="cap">{t['hero']}</div><div style="height:2.5mm"></div><dl>{web}</dl></div>
<div class="box safety"><h2>{t['safety']}</h2><ul class="sf">{sf}</ul></div>"""
    doc = (f'<!doctype html><html lang="{t["lang"]}"><head><meta charset="utf-8"><title>{html.escape(t["title"])}</title>'
           f"<style>{CSS}</style></head><body>{page(t, 1, '', p1)}{page(t, 2, html.escape(t['p2']), p2)}</body></html>")
    return doc


def main():
    out_dir = tempfile.mkdtemp(prefix="oblatkovac-guide-")
    for lang in ("en", "sk"):
        src = os.path.join(out_dir, f"guide-{lang}.html")
        with open(src, "w", encoding="utf-8") as f:
            f.write(build(lang))
        pdf = os.path.join(DOCS, f"oblatkovac-guide-{lang}.pdf")
        subprocess.run([CHROME, "--headless=new", "--disable-gpu", "--no-pdf-header-footer", "--allow-file-access-from-files",
                        "--user-data-dir=" + os.path.join(out_dir, "profile"), f"--print-to-pdf={pdf}",
                        "file:///" + src.replace("\\", "/")], check=True, capture_output=True)
        print(pdf, os.path.getsize(pdf), "bytes")
    if "--keep-html" in sys.argv:
        print("HTML kept in", out_dir)


if __name__ == "__main__":
    main()
