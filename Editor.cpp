#include "Editor.hpp"
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/ObjectToolbox.hpp>
#include <Geode/binding/GJEffectManager.hpp>
#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/GJSpriteColor.hpp>
#include <map>

using namespace geode::prelude;

namespace deco {
namespace {
struct Entry { core::Item item; std::string frame, category; };
struct Generation {
    std::vector<Ref<GameObject>> objects;
    std::vector<std::pair<int, ccColor3B>> oldColors;
};
std::vector<Generation> history;

// The catalog comes from the game itself, so no object ID is ever hardcoded or guessed.
std::vector<Entry> const& catalog() {
    static std::vector<Entry> list;
    if (!list.empty()) return list;
    std::map<std::string, int> count;
    auto box = ObjectToolbox::sharedState();
    for (int id = 1; id < 5000; ++id) {
        auto raw = box->intKeyToFrame(id);
        if (!raw) continue;
        std::string f = raw;
        if (f.empty()) continue;
        auto obj = GameObject::createWithKey(id);
        if (!obj || obj->m_objectType != GameObjectType::Decoration) continue;
        auto has = [&](char const* s) { return f.find(s) != std::string::npos; };
        std::string cat = has("glow") ? "glow" : has("line") || has("Outline") ? "line"
            : has("spike") || has("thorn") ? "spike" : has("block") || has("square") ? "block"
            : has("cloud") || has("gear") || has("circle") || has("star") ? "background" : "detail";
        if (!has("glow") && !has("d_") && cat == "detail") continue;
        auto size = obj->getContentSize();
        if (size.width < 2 || size.height < 2 || count[cat] >= 14) continue;
        ++count[cat];
        list.push_back({ { id, size.width, size.height, cat == "glow" || cat == "line" }, f, cat });
    }
    return list;
}

bool hasGroup(GameObject* o, int group) {
    if (!o->m_groups) return false;
    for (int i = 0; i < o->m_groupCount && i < 10; ++i)
        if ((*o->m_groups)[i] == group) return true;
    return false;
}

ColorAction* colorAction(LevelEditorLayer* editor, int channel) {
    return editor->m_levelSettings->m_effectManager->getColorAction(channel);
}
void setColor(ColorAction* a, ccColor3B c) { a->m_color = c; a->m_fromColor = c; a->m_toColor = c; }

int erase(LevelEditorLayer* editor, std::vector<Ref<GameObject>> const& objects) {
    editor->m_editorUI->deselectAll();
    int n = 0;
    for (auto const& o : objects) {
        if (!editor->m_objects->containsObject(o.data())) continue;
        editor->removeObject(o.data(), true);
        ++n;
    }
    return n;
}
}

void reset() { history.clear(); }

Result<Job> prepare(std::string const& prompt, std::string const& style, int intensity,
    std::vector<std::string> const& palette) {
    auto editor = LevelEditorLayer::get();
    if (!editor) return Err("Open a level in the editor first.");
    if (catalog().empty()) return Err("Could not build the decoration catalog.");

    Job job;
    job.palette = palette;
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    auto grow = [&](CCPoint p) {
        minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
    };
    auto selected = editor->m_editorUI->getSelectedObjects();
    bool useSelection = selected && selected->count() > 1;
    if (useSelection) for (auto o : CCArrayExt<GameObject*>(selected)) grow(o->getPosition());
    else for (auto o : CCArrayExt<GameObject*>(editor->m_objects)) grow(o->getPosition());
    if (minX > maxX) return Err("The level is empty.");
    job.area = { minX - 60, minY - 90, maxX - minX + 120, maxY - minY + 240 };

    // Key: (type, y, height) -> x spans, merged to keep the request small.
    std::map<std::tuple<char, int, int>, std::vector<std::pair<int, int>>> rows;
    for (auto o : CCArrayExt<GameObject*>(editor->m_objects)) {
        if (o->m_objectType == GameObjectType::Decoration) continue;
        auto r = o->getObjectRect();
        core::Rect rect{ r.origin.x, r.origin.y, r.size.width, r.size.height };
        core::Rect around{ job.area.x - 200, job.area.y - 200, job.area.w + 400, job.area.h + 400 };
        if (!rect.hits(around)) continue;
        bool solid = o->m_objectType == GameObjectType::Solid || o->m_objectType == GameObjectType::Slope;
        bool hazard = o->m_objectType == GameObjectType::Hazard || o->m_objectType == GameObjectType::AnimatedHazard;
        job.obstacles.push_back({ rect, solid ? core::Kind::Solid : core::Kind::Critical });
        rows[{ solid ? 'S' : hazard ? 'H' : 'I', (int)rect.y, (int)rect.h }]
            .push_back({ (int)rect.x, (int)(rect.x + rect.w) });
    }
    std::string level;
    for (auto& [key, spans] : rows) {
        auto [type, y, h] = key;
        std::sort(spans.begin(), spans.end());
        auto cur = spans.front();
        auto flush = [&] { level += fmt::format("{} {} {} {} {}\n", type, cur.first, y, cur.second - cur.first, h); };
        for (auto const& s : spans) {
            if (s.first <= cur.second + 1) cur.second = std::max(cur.second, s.second);
            else { flush(); cur = s; }
        }
        flush();
    }
    if (level.size() > 40000) return Err("Area is too large. Select a part of the level and generate again.");

    std::string objects;
    for (auto const& e : catalog()) {
        job.items.push_back(e.item);
        objects += fmt::format("{} {} {} {:.0f}x{:.0f}\n", e.item.id, e.category, e.frame, e.item.w, e.item.h);
    }
    float share[] = { .35f, .65f, 1.f };
    job.limit = (size_t)(Mod::get()->getSettingValue<int64_t>("max-objects") * share[intensity]);

    job.system =
        "You decorate Geometry Dash levels. Reply with ONE JSON object only: "
        "{\"palette\":[\"#RRGGBB\",\"#RRGGBB\",\"#RRGGBB\"],\"ops\":[{id,x,y,rot,scale,flipX,flipY,color,layer,z,nx,dx,ny,dy}]}. "
        "Use only ids from the catalog. x,y is the object centre; 30 units = one block. color is a palette index 0-2. "
        "layer: -3,-1 far background; 1,3 background; 5,7,9 foreground. An op repeats nx times every dx "
        "and ny times every dy (use 1 and 0 for a single object). Never cover H (hazard) or I (interactive) "
        "rectangles. Keep the path readable, compose symmetric repeating motifs, layer background, glow and outlines.";
    job.user = fmt::format(
        "Request: {}\nStyle: {}\nMax objects: {}\nStay within x {:.0f}..{:.0f}, y {:.0f}..{:.0f}\n"
        "CATALOG (id category sprite size)\n{}LEVEL (type x y width height; S=solid)\n{}",
        prompt, style, job.limit, job.area.x, job.area.x + job.area.w, job.area.y, job.area.y + job.area.h,
        objects, level);
    return Ok(std::move(job));
}

Result<int> apply(Job const& job, std::string const& text) {
    auto editor = LevelEditorLayer::get();
    if (!editor) return Err("The editor was closed.");
    // Tolerates code fences or chatter around the JSON.
    auto a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return Err("The model did not return JSON.");
    auto parsed = matjson::parse(text.substr(a, b - a + 1));
    if (parsed.isErr()) return Err("The model returned broken JSON.");
    auto root = parsed.unwrap();

    std::vector<core::Op> ops;
    for (auto const& j : root["ops"]) {
        auto num = [&](char const* k, double d) { return (float)j[k].asDouble().unwrapOr(d); };
        auto whole = [&](char const* k, float d) { return (int)std::clamp(num(k, d), -100000.f, 100000.f); };
        if (!j["id"].isNumber() || !j["x"].isNumber() || !j["y"].isNumber()) continue;
        core::Op op;
        op.id = whole("id", 0); op.x = num("x", 0); op.y = num("y", 0);
        op.rot = num("rot", 0); op.scale = num("scale", 1); op.dx = num("dx", 0); op.dy = num("dy", 0);
        op.nx = whole("nx", 1); op.ny = whole("ny", 1); op.color = whole("color", 0);
        op.layer = whole("layer", -1); op.z = whole("z", 0);
        op.flipX = j["flipX"].asBool().unwrapOr(false);
        op.flipY = j["flipY"].asBool().unwrapOr(false);
        ops.push_back(op);
    }
    auto placements = core::validate(ops, job.items, job.obstacles, job.area, job.limit);
    if (placements.empty()) return Err("No safe objects in the answer. Try another prompt.");

    // Pick three colour channels that no object in the level uses.
    std::set<int> used;
    for (auto o : CCArrayExt<GameObject*>(editor->m_objects)) {
        if (o->m_baseColor) used.insert(o->m_baseColor->m_colorID);
        if (o->m_detailColor) used.insert(o->m_detailColor->m_colorID);
    }
    std::vector<int> channels;
    for (int c = 999; c > 0 && channels.size() < 3; --c) if (!used.count(c)) channels.push_back(c);
    if (channels.size() < 3) return Err("No free colour channels.");

    std::vector<std::string> colors = job.palette;
    if (colors.empty()) for (auto const& c : root["palette"]) colors.push_back(c.asString().unwrapOr(""));

    Generation gen;
    for (int i = 0; i < 3; ++i) {
        auto action = colorAction(editor, channels[i]);
        if (!action) continue;
        std::string hex = i < (int)colors.size() ? colors[i] : "";
        if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
        bool valid = hex.size() == 6 && hex.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
        unsigned v = valid ? (unsigned)std::stoul(hex, nullptr, 16) : 0xffffff;
        gen.oldColors.push_back({ channels[i], action->m_color });
        setColor(action, ccc3(v >> 16, (v >> 8) & 255, v & 255));
    }

    int group = (int)Mod::get()->getSettingValue<int64_t>("marker-group");
    int layer = (int)Mod::get()->getSettingValue<int64_t>("editor-layer");
    auto encode = [&](core::Op const& p, float y) {
        int ch = channels[p.color];
        return fmt::format("1,{},2,{},3,{},4,{},5,{},6,{},32,{},21,{},22,{},24,{},25,{},57,{},20,{},121,1,67,1;",
            p.id, p.x, y, (int)p.flipX, (int)p.flipY, p.rot, p.scale, ch, ch, p.layer, p.z, group, layer);
    };
    // Calibrate the vertical offset between object-string and editor coordinates.
    float offset = 0;
    auto probe = editor->createObjectsFromString(encode(placements[0], placements[0].y), true, true);
    if (!probe || probe->count() == 0) return Err("The game rejected the object data.");
    auto first = static_cast<GameObject*>(probe->objectAtIndex(0));
    offset = first->getPositionY() - placements[0].y;
    editor->removeObject(first, true);

    std::string data;
    for (auto const& p : placements) data += encode(p, p.y - offset);
    auto made = editor->createObjectsFromString(data, true, true);
    if (!made) return Err("The game rejected the object data.");
    for (auto o : CCArrayExt<GameObject*>(made)) gen.objects.push_back(o);
    int count = (int)gen.objects.size();
    history.push_back(std::move(gen));
    return Ok(count);
}

int undoLast() {
    auto editor = LevelEditorLayer::get();
    if (!editor || history.empty()) return 0;
    auto gen = std::move(history.back());
    history.pop_back();
    for (auto const& [channel, color] : gen.oldColors)
        if (auto a = colorAction(editor, channel)) setColor(a, color);
    return erase(editor, gen.objects);
}

// Works after reopening the level too: AI objects are identified by the marker group.
int removeAll() {
    auto editor = LevelEditorLayer::get();
    if (!editor) return 0;
    int group = (int)Mod::get()->getSettingValue<int64_t>("marker-group");
    std::vector<Ref<GameObject>> mine;
    for (auto o : CCArrayExt<GameObject*>(editor->m_objects))
        if (o->m_objectType == GameObjectType::Decoration && hasGroup(o, group)) mine.push_back(o);
    history.clear();
    return erase(editor, mine);
}
}
