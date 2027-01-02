#!/usr/bin/env python3
"""Builds the website into build/website. Usage: python3 website/build.py [output-dir]"""

import html
import json
import re
import shutil
import sys
from pathlib import Path

SITE = Path(__file__).resolve().parent
ROOT = SITE.parent
REPO = "https://github.com/zwwmWM/zwwm/blob/main/"
ASSETS = ["index.html", "style.css", "main.js", "docs.css", "docs.js", "fonts"]

C = "CONFIG.md"
P = "zwwm-protocols/README.md"

# (slug, title, description, sources); a source is FILE, or (FILE, HEADING, [subheadings to leave out]).
PAGES = [
    ("Start here", [
        ("index", "zwwm documentation", "Install, configure, script and extend zwwm.", ["website/docs/index.md"]),
        ("install", "Install", "Packages for Arch, Fedora and Void, and what other systems need.", ["website/docs/install.md"]),
        ("nixos", "NixOS and Nix", "The flake's NixOS and Home Manager modules, packages and overlay.", ["website/docs/nixos.md"]),
        ("build", "Build from source", "Requirements, Meson, CMake, options and installed files.", ["website/docs/build.md"]),
        ("running", "Run zwwm", "Sessions, backends, command line and environment variables.", ["website/docs/running.md"]),
        ("first-steps", "First steps", "Default keys and the first changes to make.", ["website/docs/first-steps.md"]),
        ("troubleshooting", "Troubleshooting", "Read the log and fix common problems.", ["website/docs/troubleshooting.md"]),
    ]),
    ("Configuration", [
        ("config-files", "Config files", "Where the config lives, imports and live reload.",
         [(C, "Configuration File", []), (C, "Imports", []), (C, "Reloading", []), (C, "Current Caveats", [])]),
        ("config-language", "Config language", "The syntax of .zw files.",
         [(C, "Language Basics", []), ("zw-lang/README.md", "Syntax", [])]),
        ("bindings", "Bindings", "Keys, mouse buttons, triggers and every action.", [(C, "Bindings", [])]),
        ("layouts", "Layouts and overview", "Master-stack, focus-fibonacci, endless canvas and the overview.",
         [(C, "Layout", []), (C, "Overview backdrop", [])]),
        ("rules", "Window and layer rules", "Change windows and panels by app ID, title or namespace.",
         [(C, "Window Rules", []), (C, "Layer Rules", [])]),
        ("outputs", "Monitors", "Mode, scale, rotation, placement and bit depth.", [(C, "Output", ["HDR", "Tearing"])]),
        ("hdr", "HDR and tearing", "HDR10 output, direct scanout and tearing for games.", [(C, "HDR", []), (C, "Tearing", [])]),
        ("input", "Input and keyboard", "Focus, scrolling and XKB layouts.", [(C, "Input", []), (C, "Keyboard", [])]),
        ("animations", "Animations", "Durations, curves and close behaviour.", [(C, "Animations", [])]),
        ("shaders", "Shaders", "Window, border, shadow and background effects.", [(C, "User Shaders", ["Shader ABI"])]),
        ("shader-abi", "Shader interface", "What zwwm.glsl gives your shaders.", [(C, "Shader ABI", [])]),
        ("mobile", "Mobile", "One app per screen, edge swipes and long presses.", [(C, "Mobile", [])]),
        ("xwayland", "Xwayland", "How X11 apps are scaled.", [(C, "Xwayland", [])]),
        ("environment", "Environment and autostart", "Variables, cursor theme and startup commands.",
         [(C, "Environment", []), (C, "Autostart", [])]),
    ]),
    ("Tools", [
        ("zwwmctl", "zwwmctl", "Read state, run actions and follow events.", ["website/docs/zwwmctl.md"]),
        ("screenshot", "zwwm-screenshot", "Regions, windows, screens and colours.", ["zwwm-screenshot/README.md"]),
        ("zterm", "zterm", "The Vulkan terminal.", ["zterm/README.md", "website/docs/zterm-options.md"]),
        ("portal", "Desktop portal", "Screen sharing, screenshots, file dialogs and settings.", ["xdg-desktop-portal-zwwm/README.md"]),
    ]),
    ("Extend zwwm", [
        ("plugins", "Plugins", "Native C++ modules with actions, events and gestures.", ["PLUGINS.md"]),
        ("external-wm", "External window managers", "Take over config, focus and layout from another process.",
         [(P, "External window managers", [])]),
        ("protocols", "Wayland protocols", "Everything zwwm offers to clients.",
         ["website/docs/protocols.md", (P, "Project protocols", []), (P, "Virtual keyboard", [])]),
        ("colour", "Colour management", "Tag HDR, wide-gamut and ACES content with one request.", ["website/docs/colour.md"]),
        ("zxml", "zxml format", "Write protocols in a C++-like source and generate code.", ["zwwm-protocols/ZXML.md"]),
    ]),
    ("Internals", [
        ("architecture", "Architecture", "The parts, start-up and the path of a frame.", ["website/docs/architecture.md"]),
        ("rendering", "Rendering", "Vulkan, sync, colour and capture.",
         ["website/docs/rendering.md", "zwwm-renderer/README.md", "zwwm-vlk/README.md"]),
        ("zwayland", "zwayland", "The Wayland server and client runtime.", ["website/docs/zwayland.md"]),
        ("zw-lang", "zw-lang library", "Parse and validate .zw files from C++.", [("zw-lang/README.md", "API", [])]),
    ]),
    ("Project", [
        ("contributing", "Contributing", "Workflow, checks and rules for changes.", ["CONTRIBUTING.md"]),
        ("changelog", "Changelog", "What changed in each release.", ["CHANGELOG.md"]),
        ("license", "License", "zwwm is BSD 3-Clause.", ["website/docs/license.md"]),
    ]),
]

LANGS = {"zw": "--", "sh": "#", "nix": "#", "cpp": "//", "c": "//", "glsl": "//"}
HEADING = re.compile(r"^(#{1,6}) (.+?)\s*$")


def slugify(text):
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", text).replace("`", "").lower()
    return re.sub(r"[^\w\- ]", "", text).strip().replace(" ", "-")


def read(path):
    return re.sub(r"<!--.*?-->\n?", "", (ROOT / path).read_text(encoding="utf-8"), flags=re.S).split("\n")


def headings(lines):
    fenced = False
    for i, line in enumerate(lines):
        if line.lstrip().startswith("```"):
            fenced = not fenced
        elif not fenced and (m := HEADING.match(line)):
            yield i, len(m[1]), m[2]


def section(lines, title):
    found = [(i, level, text) for i, level, text in headings(lines)]
    for n, (i, level, text) in enumerate(found):
        if text == title:
            end = next((j for j, other, _ in found[n + 1:] if other <= level), len(lines))
            return i, end, level
    raise SystemExit(f"build.py: no heading '{title}'")


def load(source, alone):
    path, title, leave_out = (source, None, []) if isinstance(source, str) else source
    lines = read(path)
    if title is None:
        first = next((i for i, level, _ in headings(lines) if level == 1), None)
        body = lines if first is None else lines[first + 1:]
        own = None if first is None else HEADING.match(lines[first])[2]
        return path, body, 0, own
    start, end, level = section(lines, title)
    body = lines[start:end]
    for name in leave_out:
        a, b, _ = section(body, name)
        body = body[:a] + body[b:]
    if alone:
        return path, body[1:], level - 1, title
    return path, body, level - 2, None


class Renderer:
    def __init__(self, path, resolve):
        self.path, self.resolve = path, resolve
        self.toc, self.records, self.used = [], [], {}
        self.heading = ("", "")

    def inline(self, text):
        kept = []

        def keep(value):
            kept.append(value)
            return f"\0{len(kept) - 1}\0"

        def link(m):
            href = html.escape(self.resolve(self.path, m[2]), quote=True)
            return keep(f'<a href="{href}">') + m[1] + keep("</a>")

        text = re.sub(r"(`+)(.+?)\1", lambda m: keep(f"<code>{html.escape(m[2])}</code>"), text)
        text = re.sub(r"(?<!!)\[([^\]]+)\]\(([^)\s]+)\)", link, text)
        text = html.escape(text, quote=False)
        text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
        while "\0" in text:
            text = re.sub("\0(\\d+)\0", lambda m: kept[int(m[1])], text)
        return text

    def code(self, lang, body):
        mark = LANGS.get(lang)
        if mark is None:
            return html.escape(body)
        pattern = re.compile(r'("(?:\\.|[^"\\\n])*")|((?:^|(?<=\s))' + re.escape(mark) + r"[^\n]*)", re.M)
        out, at = [], 0
        for m in pattern.finditer(body):
            out.append(html.escape(body[at:m.start()]))
            out.append(f'<span class="{"s" if m[1] else "c"}">{html.escape(m[0])}</span>')
            at = m.end()
        return "".join(out) + html.escape(body[at:])

    def note(self, text):
        plain = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text).replace("`", "").replace("**", "")
        self.records.append((*self.heading, re.sub(r"\s+", " ", plain).strip()))

    @staticmethod
    def cells(row):
        parts = re.split(r"\|(?=(?:[^`]*`[^`]*`)*[^`]*$)", row.strip().strip("|"))
        return [p.strip() for p in parts]

    def render(self, lines, shift):
        out, i = [], 0
        while i < len(lines):
            line = lines[i]
            if not line.strip():
                i += 1
            elif line.startswith("```"):
                lang, body, i = line[3:].strip(), [], i + 1
                while not lines[i].startswith("```"):
                    body.append(lines[i])
                    i += 1
                i += 1
                self.note(" ".join(body))
                out.append(f'<div class="code"><pre tabindex="0">{self.code(lang, chr(10).join(body))}</pre></div>')
            elif m := HEADING.match(line):
                level = min(max(len(m[1]) - shift, 2), 4)
                ident = slugify(m[2])
                self.used[ident] = self.used.get(ident, -1) + 1
                if self.used[ident]:
                    ident += f"-{self.used[ident]}"
                text = self.inline(m[2])
                self.toc.append((level, ident, re.sub(r"<[^>]+>", "", text)))
                self.heading = (ident, html.unescape(re.sub(r"<[^>]+>", "", text)))
                out.append(f'<h{level} id="{ident}">{text}<a class="anchor" href="#{ident}" aria-label="Link to this section">#</a></h{level}>')
                i += 1
            elif line.startswith(">"):
                body = []
                while i < len(lines) and lines[i].startswith(">"):
                    body.append(lines[i][1:].strip())
                    i += 1
                kind = re.match(r"\[!(\w+)\]", body[0])
                text = " ".join(body[1:] if kind else body)
                self.note(text)
                out.append(f'<p class="callout">{self.inline(text)}</p>')
            elif line.startswith("|"):
                rows = []
                while i < len(lines) and lines[i].startswith("|"):
                    rows.append(self.cells(lines[i]))
                    i += 1
                for row in rows[2:]:
                    self.note(" ".join(row))
                right = [c.endswith(":") for c in rows[1]]

                def label(n, tag):
                    if tag == "th":
                        return " scope=col"
                    return f' data-label="{html.escape(rows[0][n])}"' if n and n < len(rows[0]) else ""

                def tr(row, tag):
                    return "<tr>" + "".join(
                        f'<{tag}{" class=num" if n < len(right) and right[n] else ""}{label(n, tag)}><span>{self.inline(c)}</span></{tag}>'
                        for n, c in enumerate(row)) + "</tr>"

                out.append(f'<div class="scroll" tabindex="0"><table{" class=wide" if len(rows[0]) > 2 else ""}><thead>' + tr(rows[0], "th") + "</thead><tbody>" +
                           "".join(tr(r, "td") for r in rows[2:]) + "</tbody></table></div>")
            elif m := re.match(r"(?:[-*]|\d+\.) ", line):
                tag = "ol" if line[0].isdigit() else "ul"
                items = []
                while i < len(lines):
                    if re.match(r"(?:[-*]|\d+\.) ", lines[i]):
                        items.append(re.sub(r"^(?:[-*]|\d+\.) ", "", lines[i]))
                    elif lines[i].startswith("  ") and lines[i].strip():
                        items[-1] += " " + lines[i].strip()
                    else:
                        break
                    i += 1
                for item in items:
                    self.note(item)
                out.append(f"<{tag}>" + "".join(f"<li>{self.inline(x)}</li>" for x in items) + f"</{tag}>")
            else:
                body = []
                while i < len(lines) and lines[i].strip() and not re.match(r"```|#{1,6} |\||>|[-*] ", lines[i]):
                    body.append(lines[i].strip())
                    i += 1
                if not body:
                    raise SystemExit(f"build.py: cannot read '{line}' in {self.path}")
                self.note(" ".join(body))
                out.append(f"<p>{self.inline(' '.join(body))}</p>")
        return "\n".join(out)


def main():
    out = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build" / "website"
    flat = [page for _, pages in PAGES for page in pages]

    anchors, files, covered = {}, {}, set()
    for slug, _, _, sources in flat:
        for n, source in enumerate(sources):
            path, body, _, own = load(source, len(sources) == 1)
            files.setdefault(path, slug)
            if own is not None and not (isinstance(source, str) and n):
                anchors.setdefault((path, slugify(own)), f"{slug}.html")
            for _, _, text in headings(body):
                anchors.setdefault((path, slugify(text)), f"{slug}.html#{slugify(text)}")
            if path == C:
                covered.add(source[1])
    missing = [text for _, level, text in headings(read(C)) if level == 2 and text not in covered]
    if missing:
        raise SystemExit("build.py: CONFIG.md sections without a page: " + ", ".join(missing))

    def resolve(path, href):
        if re.match(r"[a-z]+:", href):
            return href
        target, _, fragment = href.partition("#")
        full = path if not target else str((ROOT / path).parent.joinpath(target).resolve().relative_to(ROOT))
        if fragment:
            if (full, fragment) in anchors:
                return anchors[full, fragment]
            if full in files:
                raise SystemExit(f"build.py: broken link {href} in {path}")
        if full in files:
            return files[full] + ".html"
        if not (ROOT / full).exists():
            raise SystemExit(f"build.py: broken link {href} in {path}")
        return REPO + full + (f"#{fragment}" if fragment else "")

    template = (SITE / "docs" / "template.html").read_text(encoding="utf-8")
    search, built = [], {}
    for at, (slug, title, description, sources) in enumerate(flat):
        parts, toc, used = [], [], {}
        for n, source in enumerate(sources):
            path, body, shift, own = load(source, len(sources) == 1)
            renderer = Renderer(path, resolve)
            renderer.used = used
            if n and isinstance(source, str) and own is not None:
                body = [f"## {own}"] + [re.sub(r"^## ", "### ", x) for x in body]
            parts.append(renderer.render(body, shift))
            toc += renderer.toc
            grouped = {}
            for ident, heading, text in renderer.records:
                grouped.setdefault((ident, heading), []).append(text)
            search += [[slug, title, ident, heading, " ".join(text)] for (ident, heading), text in grouped.items()]

        nav = "".join(
            f"<h2>{html.escape(group)}</h2><ul>" + "".join(
                f'<li><a href="{s}.html"{" aria-current=page" if s == slug else ""}>{html.escape("Overview" if s == "index" else t)}</a></li>'
                for s, t, _, _ in pages) + "</ul>"
            for group, pages in PAGES)
        shown = [x for x in toc if x[0] <= (2 if slug == "changelog" else 3)]
        contents = "" if len(shown) < 2 else (
            '<nav class="toc" aria-label="On this page"><h2>On this page</h2><ul>' +
            "".join(f'<li class="l{level}"><a href="#{ident}">{text}</a></li>' for level, ident, text in shown) + "</ul></nav>")
        step = ""
        if at:
            step += f'<a rel="prev" href="{flat[at - 1][0]}.html"><span>Previous</span>{html.escape(flat[at - 1][1])}</a>'
        if at + 1 < len(flat):
            step += f'<a rel="next" href="{flat[at + 1][0]}.html"><span>Next</span>{html.escape(flat[at + 1][1])}</a>'
        origins = list(dict.fromkeys(s if isinstance(s, str) else s[0] for s in sources))
        edit = ", ".join(f'<a href="{REPO}{o}">{html.escape(o)}</a>' for o in origins)
        values = {"title": html.escape(title), "description": html.escape(description), "nav": nav,
                  "body": "\n".join(parts), "toc": contents, "step": step, "edit": edit}
        page = re.sub(r"\{\{(\w+)\}\}", lambda m: values[m[1]], template)
        built[slug] = page

    if out.exists():
        if not (out / "docs" / "search.js").exists() and any(out.iterdir()):
            raise SystemExit(f"build.py: {out} is not an earlier website build; not replacing it")
        shutil.rmtree(out)
    (out / "docs").mkdir(parents=True)
    for name in ASSETS:
        source = SITE / name
        (shutil.copytree if source.is_dir() else shutil.copy)(source, out / name)

    for slug, page in built.items():
        (out / "docs" / f"{slug}.html").write_text(page, encoding="utf-8")
    data = json.dumps(search, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/")
    (out / "docs" / "search.js").write_text(f"const SEARCH={data};\n", encoding="utf-8")
    print(f"built {len(flat)} documentation pages in {out}")


main()
