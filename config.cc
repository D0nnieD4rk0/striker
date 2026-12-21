// Goose v2026.6 has no TOML reader. Keep toml++ and its C++ ABI on this
// side of the native boundary; Goose owns config discovery and application.
#include <toml++/toml.hpp>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <utility>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "native.h"

namespace {
struct File {
    int fd;
    ~File() { if (fd >= 0) close(fd); }
};

struct Stamp {
    int status;
    struct stat info;
};

Stamp stamp(const char *path)
{
    Stamp result{};
    if (stat(path, &result.info) < 0) result.status = errno;
    return result;
}

bool changed(const Stamp &a, const Stamp &b)
{
    if (a.status != b.status) return true;
    if (a.status) return false;
    const auto &x = a.info;
    const auto &y = b.info;
    return x.st_dev != y.st_dev || x.st_ino != y.st_ino || x.st_mode != y.st_mode || x.st_size != y.st_size ||
           x.st_mtim.tv_sec != y.st_mtim.tv_sec || x.st_mtim.tv_nsec != y.st_mtim.tv_nsec ||
           x.st_ctim.tv_sec != y.st_ctim.tv_sec || x.st_ctim.tv_nsec != y.st_ctim.tv_nsec;
}

struct Watch {
    struct Source { std::string path; Stamp state; };
    std::vector<Source> active, attempted, pending;
    bool retry = false;
};

struct Diagnostics {
    ConfigReport &report;
    int invalid(const char *path, toml::source_position pos, const char *message) const
    {
        if (!report.message[0]) {
            const size_t len = std::strlen(path);
            std::snprintf(report.path, sizeof report.path, "%s%s", len >= sizeof report.path ? "..." : "",
                          len >= sizeof report.path ? path+len-(sizeof report.path-4) : path);
            std::snprintf(report.message, sizeof report.message, "%s", message);
            report.line = int32_t(pos.line);
            report.column = int32_t(pos.column);
        }
        return 0;
    }

    int error(const char *path, const char *message) const { return invalid(path, {}, message); }
};

bool set_color(const toml::node &node, uint32_t &out)
{
    const auto *value = node.as_string();
    if (!value) return false;
    const auto &s = value->get();
    size_t prefix = s.compare(0, 1, "#") == 0 ? 1 : s.compare(0, 2, "0x") == 0 ? 2 : 0;
    if (!prefix || s.size() != prefix+6) return false;
    uint32_t rgb;
    const auto end = s.data()+s.size();
    const auto parsed = std::from_chars(s.data()+prefix, end, rgb, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
    out = 0xff000000 | rgb;
    return true;
}

int apply_colors(const char *path, const toml::table &config, Theme &theme, const Diagnostics &diag)
{
    const auto *node = config.get("colors");
    if (!node) return 1;
    const auto *colors = node->as_table();
    if (!colors) return diag.invalid(path, node->source().begin, "colors must be a table");
    const char *ansi[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"};
    const char *primary[] = {"foreground", "background"};
    const char *groups[] = {"primary", "normal", "bright"};
    uint32_t *primary_values[] = {&theme.fg, &theme.bg};
    for (size_t g = 0; g < 3; ++g) {
        const auto *group = colors->get(groups[g]);
        if (!group) continue;
        const auto *table = group->as_table();
        if (!table) return diag.invalid(path, group->source().begin, "colors.primary, normal, and bright must be tables");
        for (size_t i = 0; i < (g == 0 ? 2 : 8); ++i) {
            const auto *node = table->get(g == 0 ? primary[i] : ansi[i]);
            auto &value = g == 0 ? *primary_values[i] : theme.palette[(g-1)*8+i];
            if (node && !set_color(*node, value))
                return diag.invalid(path, node->source().begin, "expected a color string (#RRGGBB or 0xRRGGBB)");
        }
    }
    if (const auto *indexed = colors->get("indexed_colors")) {
        const auto *array = indexed->as_array();
        if (!array) return diag.invalid(path, indexed->source().begin, "colors.indexed_colors must be an array of tables");
        for (const auto &entry : *array) {
            const auto *table = entry.as_table();
            const auto *index = table ? table->get_as<int64_t>("index") : nullptr;
            if (!index || index->get() < 0 || index->get() > 255)
                return diag.invalid(path, entry.source().begin, "colors.indexed_colors requires an integer index from 0 to 255");
            const auto *color = table->get("color");
            if (!color || !set_color(*color, theme.palette[index->get()]))
                return diag.invalid(path, entry.source().begin, "colors.indexed_colors requires a color string (#RRGGBB or 0xRRGGBB)");
        }
    }
    return 1;
}

bool font_string(const toml::node *node, char (&out)[FONT_NAME_LIMIT])
{
    const auto *value = node ? node->as_string() : nullptr;
    if (!value || value->get().empty() || value->get().size() >= sizeof out ||
        value->get().find('\0') != std::string::npos) return false;
    std::memcpy(out, value->get().c_str(), value->get().size()+1);
    return true;
}

int font_face(const char *path, const toml::node &node, const char *name, FontFace &out, const Diagnostics &diag)
{
    const std::string label = std::string("font.")+name;
    const auto *table = node.as_table();
    if (!table) return diag.invalid(path, node.source().begin, (label+" must be a table").c_str());
    for (auto &&[key, value] : *table) {
        if (key != "family" && key != "style")
            return diag.invalid(path, key.source().begin, ("unknown setting "+label+"."+std::string(key.str())).c_str());
    }
    const auto *family = table->get("family");
    const auto *style = table->get("style");
    if (!font_string(family, out.family))
        return diag.invalid(path, (family ? family : &node)->source().begin, (label+".family must be a non-empty string (at most 255 bytes)").c_str());
    if (!font_string(style, out.style))
        return diag.invalid(path, (style ? style : &node)->source().begin, (label+".style must be a non-empty string (at most 255 bytes)").c_str());
    return 1;
}

struct ImportLimits {
    size_t remaining = 16*1024*1024;
    unsigned imports = 0;
    struct { dev_t dev; ino_t ino; } ancestors[32];
    std::vector<Watch::Source> *sources;
};

int load(const char *path, bool required, Config *out, ImportLimits &limits, size_t depth, const Diagnostics &diag)
{
    try {
        if (limits.sources) limits.sources->push_back({path, stamp(path)});
        File f{open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
        if (f.fd < 0) return !required && errno == ENOENT ? 1 : diag.error(path, std::strerror(errno));
        struct stat info;
        if (fstat(f.fd, &info) < 0) return diag.error(path, std::strerror(errno));
        if (!S_ISREG(info.st_mode)) return diag.error(path, "config must be a regular file");
        for (size_t i = 0; i < depth; ++i)
            if (limits.ancestors[i].dev == info.st_dev && limits.ancestors[i].ino == info.st_ino)
                return diag.error(path, "config import cycle");
        limits.ancestors[depth] = {info.st_dev, info.st_ino};
        std::string text;
        char buf[8192];
        for (;;) {
            ssize_t n = read(f.fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return diag.error(path, std::strerror(errno));
            if (n == 0) break;
            const bool over_total = size_t(n) > limits.remaining;
            limits.remaining = over_total ? 0 : limits.remaining-size_t(n);
            if (text.size()+size_t(n) > 1024*1024) return diag.error(path, "config exceeds 1 MiB");
            if (over_total) return diag.error(path, "config imports exceed 16 MiB total");
            text.append(buf, size_t(n));
        }
        const auto config = toml::parse(text);
        bool imports_ok = true;
        if (const auto *general = config.get("general")) {
            const auto *table = general->as_table();
            if (!table) return diag.invalid(path, general->source().begin, "general must be a table");
            for (auto &&[key, node] : *table) {
                if (key != "import") {
                    if (depth == 0) return diag.invalid(path, key.source().begin, "unknown setting in general (expected import)");
                    continue;
                }
                const auto *imports = node.as_array();
                if (!imports) return diag.invalid(path, node.source().begin, "general.import must be an array of paths");
                for (const auto &entry : *imports) {
                    const auto *value = entry.as_string();
                    if (!value || value->get().empty() || value->get().find('\0') != std::string::npos)
                        return diag.invalid(path, entry.source().begin, "general.import requires a non-empty file path");
                    if (depth+1 == sizeof limits.ancestors / sizeof limits.ancestors[0])
                        return diag.error(path, "config import depth limit");
                    if (limits.imports >= 256) return diag.error(path, "config import count limit");
                    ++limits.imports;
                    const auto &child = value->get();
                    std::string resolved;
                    if (child.compare(0, 2, "~/") == 0) {
                        const auto *home = std::getenv("HOME");
                        if (!home || *home != '/') return diag.error(path, "config import ~/ requires an absolute HOME");
                        resolved = std::string(home)+child.substr(1);
                    } else if (child[0] == '/') {
                        resolved = child;
                    } else {
                        const std::string_view parent(path);
                        resolved = parent.substr(0, parent.rfind('/')+1);
                        resolved += child;
                    }
                    if (!load(resolved.c_str(), true, out, limits, depth+1, diag)) {
                        imports_ok = false;
                        if (!limits.sources) return 0;
                    }
                }
            }
        }
        if (!imports_ok || !apply_colors(path, config, out->theme, diag)) return 0;
        if (depth != 0) return 1;
        for (auto &&[section, node] : config) {
            if (section == "general" || section == "colors") continue;
            const bool window = section == "window";
            const bool terminal = section == "terminal";
            const bool scrolling = section == "scrolling";
            const bool font = section == "font";
            const bool selection = section == "selection";
            if (!window && !terminal && !scrolling && !font && !selection)
                return diag.invalid(path, node.source().begin, "unknown section (expected general, colors, window, font, terminal, scrolling, or selection)");
            const auto *table = node.as_table();
            if (!table) return diag.invalid(path, node.source().begin, window ? "window must be a table" :
                                       terminal ? "terminal must be a table" :
                                       scrolling ? "scrolling must be a table" :
                                       selection ? "selection must be a table" : "font must be a table");
            if (font && table->contains("path") && table->contains("normal"))
                return diag.invalid(path, table->get("normal")->source().begin, "font.path and font.normal cannot be used together");
            for (auto &&[key, value] : *table) {
                if (window && key == "opacity") {
                    const auto alpha = value.as_integer();
                    if (!alpha || alpha->get() < 0 || alpha->get() > 255)
                        return diag.invalid(path, value.source().begin, "window.opacity must be an integer from 0 to 255");
                    out->opacity = uint32_t(alpha->get());
                } else if (window && key == "padding") {
                    const auto *padding = value.as_table();
                    if (!padding) return diag.invalid(path, value.source().begin, "window.padding must be a table");
                    for (auto &&[axis, amount] : *padding) {
                        if (axis != "x" && axis != "y") {
                            return diag.invalid(path, axis.source().begin, ("unknown setting window.padding."+std::string(axis.str())).c_str());
                        }
                        const auto *pixels = amount.as_integer();
                        if (!pixels || pixels->get() < 0 || pixels->get() > 256)
                            return diag.invalid(path, amount.source().begin, axis == "x" ?
                                           "window.padding.x must be an integer from 0 to 256" :
                                           "window.padding.y must be an integer from 0 to 256");
                        (axis == "x" ? out->padding.x : out->padding.y) = int32_t(pixels->get());
                    }
                } else if (window && key == "decorations") {
                    const auto mode = value.as_string();
                    if (mode && mode->get() == "none") out->decorations = DECORATIONS_NONE;
                    else if (mode && mode->get() == "auto") out->decorations = DECORATIONS_AUTO;
                    else return diag.invalid(path, value.source().begin, "window.decorations must be \"none\" or \"auto\"");
                } else if (window && key == "typing_animation") {
                    const auto mode = value.as_string();
                    if (mode && mode->get() == "off") out->typing_animation = TYPING_OFF;
                    else if (mode && mode->get() == "bounce") out->typing_animation = TYPING_BOUNCE;
                    else if (mode && mode->get() == "pop") out->typing_animation = TYPING_POP;
                    else if (mode && mode->get() == "fade") out->typing_animation = TYPING_FADE;
                    else return diag.invalid(path, value.source().begin, "window.typing_animation must be \"bounce\", \"off\", \"pop\", or \"fade\"");
                } else if (window && key == "cursor_animation") {
                    const auto mode = value.as_string();
                    if (mode && mode->get() == "off") out->cursor_animation = CURSOR_OFF;
                    else if (mode && mode->get() == "neovide") out->cursor_animation = CURSOR_NEOVIDE;
                    else return diag.invalid(path, value.source().begin, "window.cursor_animation must be \"off\" or \"neovide\"");
                } else if (window && key == "cursor_animation_strength") {
                    const auto strength = value.as_string();
                    if (strength && strength->get() == "weak") out->cursor_animation_strength = CURSOR_WEAK;
                    else if (strength && strength->get() == "medium") out->cursor_animation_strength = CURSOR_MEDIUM;
                    else if (strength && strength->get() == "strong") out->cursor_animation_strength = CURSOR_STRONG;
                    else return diag.invalid(path, value.source().begin, "window.cursor_animation_strength must be \"weak\", \"medium\", or \"strong\"");
                } else if (window && key == "cursor_shape") {
                    const auto shape = value.as_string();
                    if (shape && shape->get() == "underline") out->cursor_shape = CURSOR_UNDERLINE;
                    else if (shape && shape->get() == "block") out->cursor_shape = CURSOR_BLOCK;
                    else if (shape && shape->get() == "beam") out->cursor_shape = CURSOR_BEAM;
                    else return diag.invalid(path, value.source().begin, "window.cursor_shape must be \"underline\", \"block\", or \"beam\"");
                } else if (terminal && key == "notifications") {
                    const auto enabled = value.as_boolean();
                    if (!enabled) return diag.invalid(path, value.source().begin, "terminal.notifications must be a boolean");
                    out->notifications = enabled->get();
                } else if (scrolling && key == "lines_per_tick") {
                    const auto lines = value.as_integer();
                    if (!lines || lines->get() < 1 || lines->get() > 100)
                        return diag.invalid(path, value.source().begin, "scrolling.lines_per_tick must be an integer from 1 to 100");
                    out->lines_per_tick = int32_t(lines->get());
                } else if (scrolling && key == "history") {
                    const auto lines = value.as_integer();
                    if (!lines || lines->get() < 0 || lines->get() > HISTORY_MAX)
                        return diag.invalid(path, value.source().begin, "scrolling.history must be an integer from 0 to 10000");
                    out->history = int32_t(lines->get());
                } else if (selection && key == "copy_on_select") {
                    const auto enabled = value.as_boolean();
                    if (!enabled) return diag.invalid(path, value.source().begin, "selection.copy_on_select must be a boolean");
                    out->copy_on_select = enabled->get();
                } else if (font && key == "path") {
                    const auto name = value.as_string();
                    if (!name || name->get().empty() || name->get().size() >= sizeof out->font_path ||
                        name->get().find('\0') != std::string::npos)
                        return diag.invalid(path, value.source().begin, "font.path must be a non-empty file path (at most 4095 bytes)");
                    std::memcpy(out->font_path, name->get().c_str(), name->get().size()+1);
                    diag.report.font_lines[FONT_STYLES] = int32_t(value.source().begin.line);
                } else if (font && key == "size") {
                    const auto *real = value.as_floating_point();
                    const auto *integer = value.as_integer();
                    const double size = real ? real->get() : integer ? double(integer->get()) : 0.0;
                    if (!(size >= FONT_MIN_POINTS && size <= FONT_MAX_POINTS))
                        return diag.invalid(path, value.source().begin, "font.size must be a number from 7.2 to 24 points");
                    out->font.size = float(size);
                } else if (font && (key == "normal" || key == "bold" || key == "italic" || key == "bold_italic")) {
                    const int slot = key == "normal" ? FONT_NORMAL : key == "bold" ? FONT_BOLD :
                                     key == "italic" ? FONT_ITALIC : FONT_BOLD_ITALIC;
                    if (!font_face(path, value, key.str().data(), out->font.faces[slot], diag)) return 0;
                    diag.report.font_lines[slot] = int32_t(value.source().begin.line);
                } else {
                    return diag.invalid(path, key.source().begin, ("unknown setting "+std::string(section.str())+"."+std::string(key.str())).c_str());
                }
            }
        }
        return 1;
    } catch (const toml::parse_error &e) {
        return diag.invalid(path, e.source().begin, ("invalid TOML: "+std::string(e.what())).c_str());
    } catch (const std::exception &e) {
        return diag.error(path, e.what());
    }
}
} // namespace

extern "C" uintptr_t st_config_watch_open(void)
{
    try { return reinterpret_cast<uintptr_t>(new Watch); }
    catch (...) { return 0; }
}

extern "C" void st_config_watch_close(uintptr_t watch) { delete reinterpret_cast<Watch *>(watch); }

extern "C" int st_config_watch_changed(uintptr_t handle)
{
    auto &watch = *reinterpret_cast<Watch *>(handle);
    bool any = watch.retry;
    watch.retry = false;
    for (auto *set : {&watch.active, &watch.attempted}) for (auto &source : *set) {
        auto state = stamp(source.path.c_str());
        any |= changed(source.state, state);
        source.state = state;
    }
    return any;
}

extern "C" int st_config_watch_validate(uintptr_t handle)
{
    auto &watch = *reinterpret_cast<Watch *>(handle);
    if (watch.pending.empty()) return CONFIG_STALE;
    for (const auto &source : watch.pending)
        if (changed(source.state, stamp(source.path.c_str()))) {
            watch.retry = true;
            return CONFIG_STALE;
        }
    return CONFIG_READY;
}

extern "C" void st_config_watch_accept(uintptr_t handle)
{
    auto &watch = *reinterpret_cast<Watch *>(handle);
    watch.active = std::move(watch.pending);
    watch.attempted.clear();
}

extern "C" int st_config_load(const char *path, int required, struct Config *out, uintptr_t handle, ConfigReport *report)
{
    *report = {};
    Diagnostics diag{*report};
    auto *watch = reinterpret_cast<Watch *>(handle);
    ImportLimits limits{};
    std::vector<Watch::Source> sources;
    if (watch) limits.sources = &sources;
    out->history = HISTORY_DEFAULT;
    out->font.size = FONT_DEFAULT_POINTS;
    int ok = load(path, required, out, limits, 0, diag);
    if (watch) {
        try {
            watch->pending.clear();
            if (ok) watch->pending = sources;
            watch->attempted = std::move(sources);
        } catch (const std::exception &e) {
            ok = diag.error(path, e.what());
        }
    }
    if (!handle && !ok) {
        if (report->line) std::fprintf(stderr, "Striker: %s:%d:%d: %s\n", report->path, report->line, report->column, report->message);
        else std::fprintf(stderr, "Striker: %s: %s\n", report->path, report->message);
    }
    return ok;
}
