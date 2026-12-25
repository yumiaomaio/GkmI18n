#include "mirror/engine/description_order.hpp"
#include "mirror/engine/description_origins.hpp"
#include "mirror/engine/description_phrases.hpp"

#include <cstdlib>
#include <dwrite.h>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <windows.h>
#include <wrl/client.h>
#include <wrl/implements.h>

using namespace GakumasLocal::DescriptionOrder;
namespace origins = GakumasLocal::DescriptionOrigins;
using Microsoft::WRL::ComPtr;
using Json = nlohmann::json;
using List = std::vector<Segment>;

namespace {
    void Require(bool ok, const char* msg) {
        if (!ok) throw std::runtime_error(msg);
    }

    void CheckHr(HRESULT hr) {
        Require(SUCCEEDED(hr), "DirectWrite failed");
    }

    std::wstring ToWide(const std::string& t) {
        if (t.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, t.c_str(), -1, nullptr, 0);
        Require(n > 0, "invalid UTF-8");
        std::wstring s(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, t.c_str(), -1, s.data(), n);
        s.pop_back();
        return s;
    }

    int EnumValue(const char* type, const char* field) {
        static std::map<std::string, int> values;
        if (!*field || std::string_view(field) == "Unknown") return 0;
        const auto key = std::string(type) + "." + field;
        return values.emplace(key, static_cast<int>(values.size()) + 1).first->second;
    }

    List ProjectList(const List& s, const Plan& p) {
        List result;
        Require(Project(s, p,
                        [&](size_t n) { result.push_back(s.at(n)); },
                        [&](size_t n, const std::string& text) {
                            auto clone = s.at(n);
                            clone.text = text;
                            result.push_back(clone);
                        }),
                "invalid plan");
        return result;
    }

    struct Run {
        std::wstring text;
        int detail = 0;
        bool colored = false;
    };

    class Sprite final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteInlineObject> {
        float em;

    public:
        explicit Sprite(float size) : em(size) {}

        HRESULT STDMETHODCALLTYPE Draw(void*, IDWriteTextRenderer*, FLOAT, FLOAT, BOOL, BOOL, IUnknown*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS* m) override {
            *m = {em * 1.15f, em * 1.15f, em * 0.95f, FALSE};
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS* m) override {
            *m = {};
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION* before,
                                                     DWRITE_BREAK_CONDITION* after) override {
            *before = DWRITE_BREAK_CONDITION_NEUTRAL;
            *after = DWRITE_BREAK_CONDITION_MAY_NOT_BREAK;
            return S_OK;
        }
    };

    struct Layout {
        ComPtr<IDWriteTextLayout> layout;
        std::vector<DWRITE_TEXT_RANGE> spans;
        std::wstring text;
        DWRITE_TEXT_METRICS metrics{};
        std::map<IUnknown*, int> detail;
        std::map<IUnknown*, bool> color;

        Layout(IDWriteFactory* factory, const std::vector<Run>& runs, float width, float size) {
            for (const auto& r : runs) {
                spans.push_back({static_cast<UINT32>(text.size()), static_cast<UINT32>(r.text.size())});
                text += r.text;
            }
            ComPtr<IDWriteTextFormat> fmt;
            CheckHr(factory->CreateTextFormat(L"Microsoft YaHei", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                              size, L"zh-CN", fmt.GetAddressOf()));
            CheckHr(factory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt.Get(),
                                              width, 4096, layout.GetAddressOf()));
            for (size_t n = 0; n < runs.size(); ++n) {
                if (!runs[n].text.empty() && (runs[n].detail || runs[n].colored)) {
                    if (runs[n].text.front() == L'\u25C6') {
                        auto sprite = Microsoft::WRL::Make<Sprite>(size);
                        CheckHr(layout->SetInlineObject(sprite.Get(), {spans[n].startPosition, 1}));
                    }
                    ComPtr<IDWriteTypography> marker;
                    CheckHr(factory->CreateTypography(marker.GetAddressOf()));
                    CheckHr(layout->SetDrawingEffect(marker.Get(), spans[n]));
                    detail[marker.Get()] = runs[n].detail;
                    color[marker.Get()] = runs[n].colored;
                }
            }
            CheckHr(layout->GetMetrics(&metrics));
            Require(metrics.height > 0 && metrics.height < 4096, "layout overflow");
        }

        struct Box {
            float x, y;
        };

        Box Center(UINT32 position) const {
            FLOAT x = 0, y = 0;
            DWRITE_HIT_TEST_METRICS hit{};
            CheckHr(layout->HitTestTextPosition(position, FALSE, &x, &y, &hit));
            Require(hit.width > 0 && hit.height > 0, "zero sized glyph");
            return {hit.left + 0.5f * hit.width, hit.top + 0.5f * hit.height};
        }

        std::pair<int, bool> Click(Box b) const {
            BOOL trailing = FALSE, inside = FALSE;
            DWRITE_HIT_TEST_METRICS hit{};
            CheckHr(layout->HitTestPoint(b.x, b.y, &trailing, &inside, &hit));
            if (!inside) return {0, false};
            ComPtr<IUnknown> marker;
            CheckHr(layout->GetDrawingEffect(hit.textPosition, marker.GetAddressOf(), nullptr));
            if (!marker) return {0, false};
            return {detail.at(marker.Get()), color.at(marker.Get())};
        }

        void Verify(const std::vector<Run>& target) const {
            for (size_t i = 0; i < target.size(); ++i) {
                for (UINT32 j = 0; j < spans[i].length; ++j) {
                    const UINT32 pos = spans[i].startPosition + j;
                    if (text[pos] == L' ' || text[pos] == L'\n' || text[pos] == L'\r') continue;
                    const auto hit = Click(Center(pos));
                    Require(hit.first == target[i].detail && hit.second == target[i].colored,
                            "wrong hit or highlight");
                }
            }
        }
    };

    using Runs = std::vector<Run>;

    void Movement(IDWriteFactory* dw, float width, float size) {
        const List source = {
            {Kind::Plain, "AA", true},
            {Kind::Plain, "BB", true},
            {Kind::Other, "\xE2\x97\x86" "XY"},
            {Kind::Plain, "CC", true},
            {Kind::Plain, "DD", true},
            {Kind::Other, "\xE2\x97\x86" "XY"}
        };
        const Plan forward{Rule::Configured, {{0}, {1}, {3}, {4}, {2}, {5}}};
        const Plan back{Rule::Configured, {{0}, {1}, {4}, {2}, {3}, {5}}};
        auto moveRuns = [](const List& s, const Plan& plan, const Runs& r) {
            Runs moved;
            Require(Project(s, plan,
                            [&](size_t i) { moved.push_back(r.at(i)); },
                            [](size_t, const std::string&) { throw std::runtime_error("unexpected clone"); }),
                    "move rejected");
            return moved;
        };
        Runs runs;
        for (const auto& p : source) runs.push_back({ToWide(p.text)});
        runs[2].detail = 101;
        runs[2].colored = runs[5].colored = true;
        runs[5].detail = 202;
        auto moved = moveRuns(source, forward, runs);
        auto restored = moveRuns(ProjectList(source, forward), back, moved);
        Layout a(dw, runs, width, size);
        Layout b(dw, moved, width, size);
        Layout c(dw, restored, width, size);
        a.Verify(runs);
        b.Verify(moved);
        c.Verify(restored);
        Require(a.text == c.text && a.text != b.text && a.metrics.height == c.metrics.height, "restore failed");
        for (UINT32 j = 0; j < 3; ++j) {
            const auto oldPt = a.Center(a.spans[2].startPosition + j);
            const auto newPt = b.Center(b.spans[4].startPosition + j);
            Require(a.Click(oldPt).first == 101 && b.Click(oldPt).first != 101, "stale third target");
            Require(b.Click(newPt).first == 101 && c.Click(newPt).first != 101, "stale fifth target");
            Require(c.Click(oldPt).first == 101 && b.Click(b.Center(b.spans[5].startPosition + j)).first == 202,
                    "detail mixup");
        }
        for (const auto& bad : std::vector<Plan>{
                 {Rule::Configured, {{0}, {2}, {2}, {5}}},
                 {Rule::Configured, {{2}}},
                 {Rule::Configured, {{5}, {2}}},
                 {Rule::Configured, {{2, "bad"}, {5}}},
                 {Rule::Configured, {{2}, {5}, {7}}}
             }) {
            Require(!Valid(source, bad), "accepted unsafe projection");
        }
    }

    namespace mock_gc {
        struct Obj {
            void* textField = nullptr;
        };

        std::map<origins::Handle, void*> weakTable;
        origins::Handle nextHandle = 0;

        origins::Handle WeakNew(void* p, bool) {
            const auto h = ++nextHandle;
            weakTable.emplace(h, p);
            return h;
        }

        void* WeakTarget(origins::Handle h) {
            const auto it = weakTable.find(h);
            return it == weakTable.end() ? nullptr : it->second;
        }

        void WeakRelease(origins::Handle h) {
            Require(weakTable.erase(h) == 1, "weak handle freed twice");
        }

        void* ReadTextField(void* p) {
            return static_cast<Obj*>(p)->textField;
        }

        void Collect(void* p) {
            for (auto& [h, target] : weakTable) {
                (void)h;
                if (target == p) target = nullptr;
            }
        }
    }

    void TestOriginsRegistry() {
        origins::RuntimeOps ops{
            &mock_gc::WeakNew,
            &mock_gc::WeakTarget,
            &mock_gc::WeakRelease,
            &mock_gc::ReadTextField
        };
        origins::Registry reg;
        const std::string owner1 = "Card|id|0|body";
        const std::string owner2 = "Card|id|1|body";
        reg.Configure({owner1, owner2}, ops);
        Require(reg.Enabled() && reg.Wants(owner1) && !reg.Wants("Other|0|body"), "wants mismatch");

        mock_gc::Obj seg0, seg1, segCopy, str0, strCopy;
        seg0.textField = &str0;
        segCopy.textField = &str0; // Shares original String object

        reg.Register(owner1, {&seg0, &seg1}, {&str0, nullptr});
        auto resolved = reg.Resolve({&seg0, &seg1, &segCopy});
        Require(resolved.size() == 3, "resolved size");
        Require(resolved[0].owner == owner1 && resolved[0].index == 0, "direct lookup");
        Require(resolved[1].owner == owner1 && resolved[1].index == 1, "second lookup");
        Require(resolved[2].owner == owner1 && resolved[2].index == 0, "inherited via text field");

        // Distinct String object without Inherit() is unknown.
        segCopy.textField = &strCopy;
        Require(reg.Resolve({&segCopy})[0].owner.empty(), "distinct text string must not match");

        // Explicit Inherit() propagates source.
        reg.Inherit(&seg0, &segCopy);
        const auto afterInherit = reg.Resolve({&segCopy});
        Require(afterInherit[0].owner == owner1 && afterInherit[0].index == 0, "inherit failed");

        // Conflict marks live object unknown.
        reg.Register(owner2, {&segCopy});
        Require(reg.Resolve({&segCopy})[0].owner.empty(), "conflict must clear owner");

        // GC collection clears stale entry and allows address reuse for new owner.
        mock_gc::Collect(&segCopy);
        Require(reg.Resolve({&segCopy})[0].owner.empty(), "collected object must be empty");
        reg.Register(owner2, {&segCopy});
        const auto reused = reg.Resolve({&segCopy});
        Require(reused[0].owner == owner2 && reused[0].index == 0, "reuse after GC failed");

        reg.Reset();
        Require(!reg.Enabled() && mock_gc::weakTable.empty(), "weak handles leaked on reset");
    }

    void TestPhrasesAndSources() {
        Phrases phrases;
        const auto row = Json::parse(R"({
            "name":"one",
            "match":[
                {"type":"Token","source":{"table":"Card","key":["id","0"],"field":"body","start":1}},
                {"type":"PlainText","text":"A"},
                {"type":"Value"}
            ],
            "emit":["X",0,{"replace":1,"text":"B"},2]
        })");
        auto other = row;
        other["name"] = "two";
        other["match"][0]["source"]["key"][1] = "1";
        other["emit"][2]["text"] = "C";

        phrases.Load(Json::array({row, other}), EnumValue,
                     [](const auto&, const char* e) { throw std::runtime_error(e); }, true);
        Require(phrases.count == 2 && phrases.definitions.size() == 2, "source load count");
        const std::string first = "Card|id|0|body";
        const std::string second = "Card|id|1|body";
        const List input = {
            {Kind::Other, "", false, EnumValue("ProduceDescriptionType", "Token")},
            {Kind::Plain, "A", true, EnumValue("ProduceDescriptionType", "PlainText")},
            {Kind::Other, "", false, EnumValue("ProduceDescriptionType", "Value")}
        };
        Require(phrases.Reorder(input).rule == Rule::None, "missing source must not match");
        const auto plan1 = phrases.Reorder(input, {{first, 1}, {first, 2}, {first, 3}});
        const auto plan2 = phrases.Reorder(input, {{second, 1}, {second, 2}, {second, 3}});
        Require(plan1.names == "one" && plan1.output.at(2).replacement == "B", "plan1 mismatch");
        Require(plan2.names == "two" && plan2.output.at(2).replacement == "C", "plan2 mismatch");

        // Malformed source rules rejected cleanly.
        int rejected = 0;
        auto bad = row;
        bad["match"][0]["source"]["table"] = "C|ard";
        phrases.Load(Json::array({bad}), EnumValue, [&](const auto&, const char*) { ++rejected; }, true);
        Require(rejected == 1 && phrases.count == 0, "malformed source not rejected");

        // Non-source self-matching emit still allowed when sourceRequired=false, rejected when true.
        rejected = 0;
        auto selfLoop = row;
        selfLoop["emit"] = Json::array({"X", 0, 1, 2});
        phrases.Load(Json::array({selfLoop}), EnumValue, [&](const auto&, const char*) { ++rejected; }, true);
        Require(rejected == 1, "re-matching source rule not rejected");
    }
}

int main() try {
    ComPtr<IDWriteFactory> dw;
    CheckHr(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                reinterpret_cast<IUnknown**>(dw.GetAddressOf())));
    int moves = 0;
    for (float size : {15.f, 23.f, 31.f}) {
        for (float width : {85.f, 155.f, 290.f, 480.f}) {
            Movement(dw.Get(), width, size);
            ++moves;
        }
    }
    TestPhrasesAndSources();
    TestOriginsRegistry();
    std::cout << "PASS description_order_tests moves=" << moves << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}
