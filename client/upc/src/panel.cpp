#include "panel.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <dwrite_3.h>
#include <filesystem>
#include <map>
#include <shellapi.h>
#include <set>
#include <thread>
#include <winrt/Windows.Foundation.Collections.h>

namespace upc::social {
    namespace {
        using winrt::Windows::Data::Json::JsonObject;
        using winrt::Windows::Data::Json::JsonValueType;
        using Clock = std::chrono::steady_clock;

        constexpr float ListTop = 250, ListBottom = 930, HeaderHeight = 68, PlayerHeight = 96;
        constexpr UINT32 Background = 0x0e0e0e, White = 0xffffff, Muted = 0x9b9b9b, Line = 0x2e2e2e,
            Field = 0x1e1e1e, Blue = 0x006ef5, Ring = 0x5b93e0, Green = 0x2fa56a, Grey = 0x6b6b6b, Raised = 0x252525;

        const std::vector<std::wstring> Keys[]{
            { L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"0" },
            { L"q", L"w", L"e", L"r", L"t", L"y", L"u", L"i", L"o", L"p" },
            { L"a", L"s", L"d", L"f", L"g", L"h", L"j", L"k", L"l", L"-" },
            { L"z", L"x", L"c", L"v", L"b", L"n", L"m", L"_", L".", L"A-Z" },
            { L"Space", L"Delete", L"Search" },
        };

        struct Action { std::wstring label, operation, id; };
        struct Entry {
            enum class Kind { Search, Header, Player, Link, Note } kind;
            std::wstring key, title, status;
            bool online = false;
            std::optional<Action> primary;
            std::vector<Action> more;
            int count = 0;
        };
        struct Reply { std::optional<JsonObject> snapshot, search; std::wstring message; bool loaded = false; };
        struct Inbox { std::mutex mutex; std::vector<Reply> replies; };
        struct Target { D2D1_RECT_F area; std::wstring key; int column; };

        std::wstring text(const JsonObject& object, const wchar_t* key) {
            const auto value = object.TryLookup(key);
            return value && value.ValueType() == JsonValueType::String ? std::wstring(value.GetString()) : std::wstring();
        }

        void load(Session& session, Reply& reply) {
            reply.loaded = true;
            const auto response = request(session, L"snapshot");
            if (response.status == 200) reply.snapshot = response.body;
            else reply.message = L"Friends are unavailable (HTTP " + std::to_wstring(response.status) + L").";
        }

        struct Fonts {
            winrt::com_ptr<IDWriteFontCollection> collection;
            std::wstring headline = L"Segoe UI", text = L"Segoe UI";
            DWRITE_FONT_STYLE headline_style = DWRITE_FONT_STYLE_NORMAL;
        };

        Fonts load_fonts(IDWriteFactory& writer, const std::wstring& folder) {
            Fonts fonts;
            if (folder.empty()) return fonts;
            winrt::com_ptr<IDWriteFactory5> factory;
            winrt::check_hresult(writer.QueryInterface(IID_PPV_ARGS(factory.put())));
            winrt::com_ptr<IDWriteFontSetBuilder1> builder;
            winrt::check_hresult(factory->CreateFontSetBuilder(builder.put()));
            for (const auto* file : { L"ccelephantmen-italic.otf", L"universltpro-regular.otf", L"universltpro-bold.otf" }) {
                winrt::com_ptr<IDWriteFontFile> font;
                if (FAILED(factory->CreateFontFileReference((std::filesystem::path(folder) / file).c_str(), nullptr, font.put()))
                    || FAILED(builder->AddFontFile(font.get()))) return fonts;
            }
            winrt::com_ptr<IDWriteFontSet> set;
            winrt::com_ptr<IDWriteFontCollection1> collection;
            if (FAILED(builder->CreateFontSet(set.put())) || FAILED(factory->CreateFontCollectionFromFontSet(set.get(), collection.put())))
                return fonts;
            UINT32 headline = 0, text = 0;
            BOOL has_headline = FALSE, has_text = FALSE;
            collection->FindFamilyName(L"CCElephantmen", &headline, &has_headline);
            collection->FindFamilyName(L"Univers LT Pro", &text, &has_text);
            if (!has_headline || !has_text) return fonts;
            winrt::com_ptr<IDWriteFontFamily> family;
            winrt::com_ptr<IDWriteFont> face;
            winrt::check_hresult(collection->GetFontFamily(headline, family.put()));
            winrt::check_hresult(family->GetFont(0, face.put()));
            fonts.collection = collection;
            fonts.headline = L"CCElephantmen";
            fonts.text = L"Univers LT Pro";
            fonts.headline_style = face->GetStyle();
            return fonts;
        }

        bool inside(const D2D1_RECT_F& area, float x, float y) {
            return x >= area.left && x < area.right && y >= area.top && y < area.bottom;
        }

        UINT32 mix(UINT32 a, UINT32 b, float t) {
            t = std::clamp(t, 0.0f, 1.0f);
            auto channel = [&](int shift) {
                const int x = (a >> shift) & 0xff, y = (b >> shift) & 0xff;
                return static_cast<UINT32>(x + (y - x) * t) & 0xff;
                };
            return (channel(16) << 16) | (channel(8) << 8) | channel(0);
        }

        UINT32 brand(const std::wstring& name) {
            if (name == L"Discord") return 0x5865f2;
            if (name == L"GitHub") return 0x2f363d;
            return 0x333333;
        }

        struct Canvas {
            ID2D1RenderTarget& target;
            IDWriteFactory& writer;
            const Fonts& fonts;
            winrt::com_ptr<ID2D1SolidColorBrush> brush;

            Canvas(ID2D1RenderTarget& target, IDWriteFactory& writer, const Fonts& fonts) : target(target), writer(writer), fonts(fonts) {
                winrt::check_hresult(target.CreateSolidColorBrush(D2D1::ColorF(White), brush.put()));
            }
            ID2D1SolidColorBrush* color(UINT32 value, float alpha = 1) {
                brush->SetColor(D2D1::ColorF(value, alpha));
                return brush.get();
            }
            void fill(D2D1_RECT_F area, UINT32 value, float radius = 0, float alpha = 1) {
                target.FillRoundedRectangle({ area, radius, radius }, color(value, alpha));
            }
            void outline(D2D1_RECT_F area, UINT32 value, float radius, float width, float alpha = 1) {
                target.DrawRoundedRectangle({ area, radius, radius }, color(value, alpha), width);
            }
            void circle(float x, float y, float radius, UINT32 value) {
                target.FillEllipse({ { x, y }, radius, radius }, color(value));
            }
            void ring(float x, float y, float radius, UINT32 value, float width) {
                target.DrawEllipse({ { x, y }, radius, radius }, color(value), width);
            }
            void line(float x1, float y1, float x2, float y2, UINT32 value, float width) {
                target.DrawLine({ x1, y1 }, { x2, y2 }, color(value), width);
            }
            winrt::com_ptr<IDWriteTextLayout> layout(const std::wstring& value, float size, DWRITE_FONT_WEIGHT weight, float width,
                bool headline = false) {
                winrt::com_ptr<IDWriteTextFormat> format;
                winrt::check_hresult(writer.CreateTextFormat((headline ? fonts.headline : fonts.text).c_str(), fonts.collection.get(),
                    weight, headline ? fonts.headline_style : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us",
                    format.put()));
                format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                winrt::com_ptr<IDWriteTextLayout> result;
                winrt::check_hresult(writer.CreateTextLayout(value.c_str(), static_cast<UINT32>(value.size()), format.get(),
                    width, size * 1.6f, result.put()));
                return result;
            }
            float measure(const std::wstring& value, float size, DWRITE_FONT_WEIGHT weight) {
                DWRITE_TEXT_METRICS metrics{};
                layout(value, size, weight, 2000)->GetMetrics(&metrics);
                return metrics.widthIncludingTrailingWhitespace;
            }
            void write(const std::wstring& value, float x, float y, float size, UINT32 shade,
                DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL) {
                target.DrawTextLayout({ x, y - size * 0.68f }, layout(value, size, weight, 900).get(), color(shade));
            }
            void headline(const std::wstring& value, float x, float y, float size) {
                target.DrawTextLayout({ x, y - size * 0.68f }, layout(value, size, DWRITE_FONT_WEIGHT_NORMAL, 900, true).get(), color(White));
            }
            void centred(const std::wstring& value, float x, float y, float size, UINT32 shade,
                DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_SEMI_BOLD) {
                write(value, x - measure(value, size, weight) / 2, y, size, shade, weight);
            }
            void boxed(const std::wstring& value, D2D1_RECT_F area, float size, UINT32 shade,
                DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_SEMI_BOLD) {
                auto text = layout(value, size, weight, area.right - area.left);
                text->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                DWRITE_LINE_METRICS line{};
                UINT32 count = 1;
                text->GetLineMetrics(&line, 1, &count);
                const float top = (area.top + area.bottom) / 2 - line.baseline + size * 0.36f;
                target.DrawTextLayout({ area.left, top }, text.get(), color(shade));
            }
            void label(const std::wstring& value, float x, float top, float bottom, float size, UINT32 shade,
                DWRITE_FONT_WEIGHT weight) {
                boxed(value, { x, top, x + measure(value, size, weight) + 2, bottom }, size, shade, weight);
            }

            void dots(float x, float y) {
                for (int i = -1; i <= 1; ++i) circle(x, y + i * 10.0f, 3, White);
            }
            void magnifier(float x, float y) {
                ring(x - 2, y - 2, 8, White, 2.6f);
                line(x + 4, y + 4, x + 11, y + 11, White, 2.6f);
            }
            void chevron(float x, float y, bool open) {
                const float tip = open ? -6.0f : 6.0f;
                line(x - 11, y - tip, x, y + tip, White, 2.8f);
                line(x, y + tip, x + 11, y - tip, White, 2.8f);
            }
            void gamepad(float x, float y, float s, UINT32 shade, UINT32 hole) {
                fill({ x - 10 * s, y - 6 * s, x + 10 * s, y + 4 * s }, shade, 5 * s);
                circle(x - 7 * s, y + 3 * s, 4 * s, shade);
                circle(x + 7 * s, y + 3 * s, 4 * s, shade);
                fill({ x - 7 * s, y - 2 * s, x - 3 * s, y }, hole);
                fill({ x - 6 * s, y - 3 * s, x - 4 * s, y + s }, hole);
                circle(x + 5 * s, y - s, 1.6f * s, hole);
            }
            void swirl(float x, float y) {
                ring(x, y, 8, White, 2);
                ring(x + 1, y + 1, 3.5f, White, 1.8f);
            }
            void outward(float x, float y, UINT32 shade) {
                line(x - 6, y + 6, x + 6, y - 6, shade, 2.4f);
                line(x - 1, y - 6, x + 6, y - 6, shade, 2.4f);
                line(x + 6, y - 6, x + 6, y + 1, shade, 2.4f);
            }
            void avatar(float x, float y, bool online) {
                circle(x, y, 36, 0x333333);
                ring(x, y - 8, 8, White, 2.6f);
                winrt::com_ptr<ID2D1Factory> factory;
                target.GetFactory(factory.put());
                winrt::com_ptr<ID2D1PathGeometry> path;
                winrt::com_ptr<ID2D1GeometrySink> sink;
                winrt::check_hresult(factory->CreatePathGeometry(path.put()));
                winrt::check_hresult(path->Open(sink.put()));
                sink->BeginFigure({ x - 15, y + 18 }, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddBezier({ { x - 15, y + 2 },{ x + 15, y + 2 },{ x + 15, y + 18 } });
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                winrt::check_hresult(sink->Close());
                target.DrawGeometry(path.get(), color(White), 2.6f);
                circle(x + 26, y + 26, 11, Background);
                circle(x + 26, y + 26, 8, online ? Green : Grey);
            }
        };

        float prompt(Canvas& canvas, float right, Device device, Button button, const std::wstring& label) {
            constexpr float y = 970, size = 24;
            const float words = canvas.measure(label, size, DWRITE_FONT_WEIGHT_NORMAL);
            canvas.write(label, right - words, y, size, White);
            float edge = right - words - 8;
            if (device == Device::Keyboard) {
                const wchar_t* key = button == Button::Accept ? L"Enter" : button == Button::Back ? L"Esc"
                    : button == Button::Erase ? L"Bksp" : L"Tab";
                const float width = canvas.measure(key, 17, DWRITE_FONT_WEIGHT_BOLD) + 14;
                canvas.fill({ edge - width, y - 13, edge, y + 13 }, White, 5);
                canvas.boxed(key, { edge - width, y - 13, edge, y + 13 }, 17, Background, DWRITE_FONT_WEIGHT_BOLD);
                return edge - width - 33;
            }
            const float x = edge - 12;
            canvas.circle(x, y, 12.5f, White);
            if (device == Device::Xbox) {
                const wchar_t* letter = button == Button::Accept ? L"A" : button == Button::Back ? L"B"
                    : button == Button::Erase ? L"X" : L"Y";
                canvas.boxed(letter, { x - 12.5f, y - 12.5f, x + 12.5f, y + 12.5f }, 18, Background, DWRITE_FONT_WEIGHT_BOLD);
            }
            else if (button == Button::Accept) {
                canvas.line(x - 5, y - 5, x + 5, y + 5, Background, 2.4f);
                canvas.line(x - 5, y + 5, x + 5, y - 5, Background, 2.4f);
            }
            else if (button == Button::Back) {
                canvas.ring(x, y, 6, Background, 2.4f);
            }
            else if (button == Button::Erase) {
                canvas.outline({ x - 5, y - 5, x + 5, y + 5 }, Background, 0, 2.2f);
            }
            else {
                canvas.line(x, y - 7, x + 6, y + 4, Background, 2.2f);
                canvas.line(x + 6, y + 4, x - 6, y + 4, Background, 2.2f);
                canvas.line(x - 6, y + 4, x, y - 7, Background, 2.2f);
            }
            return x - 12 - 33;
        }
    }

    struct Panel::State {
        std::shared_ptr<Session> session;
        std::shared_ptr<Inbox> inbox = std::make_shared<Inbox>();
        std::optional<JsonObject> snapshot, results;
        std::optional<Fonts> fonts;
        std::wstring query, message = L"Loading...";
        std::set<std::wstring> collapsed;
        std::vector<Entry> entries;
        std::vector<Target> targets;
        std::wstring focus = L"search";
        int column = 0;
        std::wstring menu;
        int menu_item = 0;
        bool keyboard = false, capitals = false;
        int key_row = 1, key_column = 0;
        float offset = 0;
        bool follow_focus = false, closed = false, changed = true, loading = false;
        Device device = Device::Keyboard;
        Clock::time_point refreshed{};
        Clock::time_point drawn{};
        float opened = 0;
        float shown_offset = 0;
        bool offset_ready = false, animating = false;

        float frame_dt = 0;
        bool motion = false;
        std::map<std::wstring, float> glow;
        std::wstring flash_id;
        Clock::time_point flash_at{};

        float lift(const std::wstring& id, bool lit) {
            float& value = glow[id];
            const float goal = lit ? 1.0f : 0.0f;
            if (frame_dt > 0) value += (goal - value) * std::min(1.0f, frame_dt * 16.0f);
            if (std::abs(value - goal) < 0.01f) value = goal;
            else motion = true;
            return value;
        }
        float flash(const std::wstring& id) {
            if (id.empty() || id != flash_id) return 0;
            const float strength = 1 - std::chrono::duration<float>(Clock::now() - flash_at).count() / 0.16f;
            if (strength <= 0) return 0;
            motion = true;
            return strength;
        }
        void mark_flash(const std::wstring& id) { flash_id = id; flash_at = Clock::now(); }

        template<class Work> void background(Work work) {
            std::thread([session = session, inbox = inbox, work] {
                Reply reply;
                try {
                    Apartment apartment;
                    work(*session, reply);
                }
                catch (const winrt::hresult_error&) { reply.message = L"The server sent an unreadable reply."; }
                catch (const std::exception&) { reply.message = L"Cannot reach the server."; }
                std::lock_guard<std::mutex> lock(inbox->mutex);
                inbox->replies.push_back(std::move(reply));
                }).detach();
        }

        void refresh() {
            if (loading) return;
            loading = true;
            refreshed = Clock::now();
            background(load);
        }

        void perform(const Action& action) {
            if (action.operation == L"refresh") { refresh(); return; }
            if (action.operation == L"link") {
                ShellExecuteW(nullptr, L"open", action.id.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return;
            }
            message = action.label + L"...";
            changed = true;
            background([action](Session& session, Reply& reply) {
                const auto response = act(session, action.operation, action.id);
                std::wstring failure;
                if (response.status != 200 && response.status != 204) {
                    failure = text(response.body, L"message");
                    if (failure.empty()) failure = L"That did not work (" + text(response.body, L"error") + L").";
                }
                load(session, reply);
                if (!failure.empty()) reply.message = failure;
                });
        }

        void search() {
            keyboard = false;
            if (query.empty()) { results.reset(); build(); return; }
            message = L"Searching...";
            changed = true;
            background([query = query](Session& session, Reply& reply) {
                std::wstring path = L"search?q=";
                for (unsigned char c : winrt::to_string(query)) {
                    wchar_t part[4];
                    swprintf_s(part, L"%%%02X", c);
                    path += part;
                }
                const auto response = request(session, path);
                if (response.status == 200) reply.search = response.body;
                else reply.message = text(response.body, L"message");
                });
        }

        void build() {
            const auto self = std::wstring(winrt::to_hstring(session->user));
            entries = { { Entry::Kind::Search, L"search" } };
            auto section = [&](const std::wstring& key, const std::wstring& title, std::vector<Entry> rows, bool keep) {
                if (rows.empty() && !keep) return;
                Entry header{ Entry::Kind::Header, key, title };
                header.count = static_cast<int>(rows.size());
                entries.push_back(header);
                if (!collapsed.count(key)) entries.insert(entries.end(), rows.begin(), rows.end());
                };
            auto player = [](const std::wstring& key, const std::wstring& name, const std::wstring& status, bool online) {
                return Entry{ Entry::Kind::Player, key, name, status, online };
                };
            std::vector<Entry> found, invites, requests, members, friends, sent, links;
            auto link = [&](const wchar_t* name, const wchar_t* detail, const std::wstring& address) {
                if (address.empty()) return;
                Entry row{ Entry::Kind::Link, std::wstring(L"link:") + name, name, detail };
                row.primary = Action{ L"Open", L"link", address };
                links.push_back(row);
                };
            link(L"Discord", L"Join the community", session->discord_url);
            link(L"GitHub", L"Source code, releases and issues", session->github_url);
            std::set<std::wstring> known;
            if (snapshot) for (const auto& value : snapshot->GetNamedArray(L"friends"))
                known.insert(text(value.GetObject(), L"id"));
            if (results) {
                for (const auto& value : results->GetNamedArray(L"players")) {
                    const auto object = value.GetObject();
                    const auto id = text(object, L"id");
                    auto row = player(L"found:" + id, text(object, L"username"),
                        known.count(id) ? L"Already your friend" : L"Player", false);
                    if (!known.count(id)) row.primary = Action{ L"Add friend", L"friends/send", id };
                    found.push_back(row);
                }
            }
            if (snapshot) {
                for (const auto& value : snapshot->GetNamedArray(L"invites")) {
                    const auto object = value.GetObject();
                    const auto id = text(object, L"id");
                    const bool incoming = text(object, L"direction") == L"incoming";
                    auto row = player(L"invite:" + id, text(object, L"username"),
                        incoming ? L"Invited you to a party" : L"Party invite sent", true);
                    if (incoming) {
                        row.primary = Action{ L"Join", L"party/accept", id };
                        row.more = { { L"Decline", L"party/decline", id } };
                        invites.push_back(row);
                    }
                    else {
                        row.more = { { L"Cancel invite", L"party/cancel", id } };
                        sent.push_back(row);
                    }
                }
                for (const auto& value : snapshot->GetNamedArray(L"requests")) {
                    const auto object = value.GetObject();
                    const auto id = text(object, L"id");
                    const bool incoming = text(object, L"direction") == L"incoming";
                    auto row = player(L"request:" + id, text(object, L"username"),
                        incoming ? L"Wants to be friends" : L"Friend request sent", false);
                    if (incoming) {
                        row.primary = Action{ L"Accept", L"friends/accept", id };
                        row.more = { { L"Decline", L"friends/decline", id } };
                        requests.push_back(row);
                    }
                    else {
                        row.more = { { L"Cancel request", L"friends/cancel", id } };
                        sent.push_back(row);
                    }
                }
                std::set<std::wstring> party_ids;
                const auto party = snapshot->GetNamedValue(L"party");
                if (party.ValueType() == JsonValueType::Object) {
                    const auto object = party.GetObject();
                    const auto leader = text(object, L"ownerProfileId");
                    const auto roster = object.GetNamedArray(L"members");
                    if (roster.Size() > 1) for (const auto& value : roster) {
                        const auto member = value.GetObject();
                        const auto id = text(member, L"id");
                        party_ids.insert(id);
                        auto row = player(L"member:" + id, text(member, L"username"),
                            id == leader ? L"Party leader" : L"In your party", member.GetNamedBoolean(L"online"));
                        if (id == self) row.more = { { L"Leave party", L"party/leave", L"" } };
                        else if (leader == self)
                            row.more = { { L"Make leader", L"party/promote", id },{ L"Remove from party", L"party/kick", id } };
                        members.push_back(row);
                    }
                }
                for (const auto& value : snapshot->GetNamedArray(L"friends")) {
                    const auto object = value.GetObject();
                    const auto id = text(object, L"id");
                    const bool online = object.GetNamedBoolean(L"online"), same = object.GetNamedBoolean(L"sameBuild");
                    auto row = player(L"friend:" + id, text(object, L"username"),
                        !online ? L"Offline" : same ? L"XDefiant" : L"XDefiant (other version)", online);
                    if (same && !party_ids.count(id)) row.primary = Action{ L"Invite", L"party/invite", id };
                    row.more = { { L"Remove friend", L"friends/remove", id } };
                    friends.push_back(row);
                }
            }
            if (results && found.empty()) entries.push_back({ Entry::Kind::Note, L"none", L"No player with that name" });
            section(L"found", L"Search results", found, false);
            section(L"invites", L"Party invites", invites, false);
            section(L"requests", L"Friend requests", requests, false);
            section(L"members", L"Party members", members, false);
            section(L"community", L"Community", links, false);
            section(L"friends", L"Friends", friends, true);
            section(L"sent", L"Sent", sent, false);
            if (std::none_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.key == focus; })) {
                focus = L"search";
                column = 0;
            }
            if (!menu.empty() && !entry(menu)) menu.clear();
            changed = true;
        }

        const Entry* entry(const std::wstring& key) const {
            for (const auto& item : entries) if (item.key == key) return &item;
            return nullptr;
        }

        std::vector<Action> options(const std::wstring& key) const {
            const auto item = entry(key);
            if (!item) return {};
            if (item->kind != Entry::Kind::Search) return item->more;
            std::vector<Action> list{ { L"Refresh", L"refresh", L"" } };
            for (const auto& row : entries)
                if (row.key.rfind(L"member:", 0) == 0) { list.push_back({ L"Leave party", L"party/leave", L"" }); break; }
            return list;
        }

        static int columns(const Entry& item) {
            if (item.kind == Entry::Kind::Search) return 2;
            return item.kind == Entry::Kind::Player && item.primary && !item.more.empty() ? 2 : 1;
        }

        void move(int step) {
            int index = 0;
            for (size_t i = 0; i < entries.size(); ++i) if (entries[i].key == focus) index = static_cast<int>(i);
            for (int next = index + step; next >= 0 && next < static_cast<int>(entries.size()); next += step) {
                if (entries[next].kind == Entry::Kind::Note) continue;
                focus = entries[next].key;
                column = std::min(column, columns(entries[next]) - 1);
                follow_focus = true;
                return;
            }
        }

        void activate() {
            const auto item = entry(focus);
            if (!item) return;
            if (item->kind == Entry::Kind::Search) {
                if (column == 1) { menu = focus; menu_item = 0; }
                else if (device == Device::Keyboard) search();
                else { keyboard = true; key_row = 1; key_column = 0; }
            }
            else if (item->kind == Entry::Kind::Header) {
                if (!collapsed.erase(item->key)) collapsed.insert(item->key);
                build();
            }
            else if (column == 0 && item->primary) {
                mark_flash(focus + L"#btn");
                perform(*item->primary);
            }
            else if (!item->more.empty()) {
                menu = focus;
                menu_item = 0;
            }
        }

        void press_key() {
            const auto& key = Keys[key_row][key_column];
            if (key == L"Search") search();
            else if (key == L"Delete") erase();
            else if (key == L"Space") append(L' ');
            else if (key == L"A-Z") capitals = !capitals;
            else append(capitals ? towupper(key[0]) : key[0]);
        }

        void append(wchar_t character) {
            if (query.size() < 32) query += character;
            changed = true;
        }

        void erase() {
            if (!query.empty()) query.pop_back();
            if (query.empty() && results && !keyboard) { results.reset(); build(); }
            changed = true;
        }
    };

    Panel::Panel(std::shared_ptr<Session> session) : state(std::make_unique<State>()) {
        state->session = std::move(session);
        state->build();
        state->refresh();
    }
    Panel::~Panel() = default;

    bool Panel::closed() const { return state->closed; }
    bool Panel::dirty() const { return state->changed || state->animating; }

    void Panel::set_device(Device device) {
        if (state->device == device) return;
        state->device = device;
        state->changed = true;
    }

    void Panel::tick() {
        std::vector<Reply> replies;
        {
            std::lock_guard<std::mutex> lock(state->inbox->mutex);
            replies.swap(state->inbox->replies);
        }
        for (auto& reply : replies) {
            if (reply.loaded) state->loading = false;
            bool rebuild = false;
            if (reply.snapshot && (!state->snapshot ||
                text(*state->snapshot, L"revision") != text(*reply.snapshot, L"revision"))) {
                state->snapshot = reply.snapshot;
                rebuild = true;
            }
            if (reply.search) {
                state->results = reply.search;
                state->collapsed.erase(L"found");
                rebuild = true;
            }
            if (!reply.message.empty() || reply.search || state->message.ends_with(L"...")) {
                state->message = reply.message;
                state->changed = true;
            }
            if (rebuild) state->build();
        }
        if (Clock::now() - state->refreshed > std::chrono::seconds(3)) state->refresh();
    }

    void Panel::press(Button button) {
        auto& s = *state;
        s.changed = true;
        if (button == Button::Exit && !s.keyboard) { s.closed = true; return; }
        if (s.keyboard) {
            const int rows = static_cast<int>(std::size(Keys));
            const int width = static_cast<int>(Keys[s.key_row].size());
            switch (button) {
            case Button::Up: s.key_row = (s.key_row + rows - 1) % rows; break;
            case Button::Down: s.key_row = (s.key_row + 1) % rows; break;
            case Button::Left: s.key_column = (s.key_column + width - 1) % width; break;
            case Button::Right: s.key_column = (s.key_column + 1) % width; break;
            case Button::Accept: s.press_key(); return;
            case Button::Erase: s.erase(); return;
            case Button::Exit: s.append(L' '); return;
            case Button::Back: s.keyboard = false; return;
            }
            s.key_column = std::min(s.key_column, static_cast<int>(Keys[s.key_row].size()) - 1);
            return;
        }
        if (!s.menu.empty()) {
            const auto list = s.options(s.menu);
            const int count = static_cast<int>(list.size());
            if (button == Button::Up) s.menu_item = std::max(0, s.menu_item - 1);
            else if (button == Button::Down) s.menu_item = std::min(count - 1, s.menu_item + 1);
            else if (button == Button::Back) s.menu.clear();
            else if (button == Button::Accept && s.menu_item < count) {
                s.menu.clear();
                s.perform(list[s.menu_item]);
            }
            return;
        }
        const auto item = s.entry(s.focus);
        switch (button) {
        case Button::Up: s.move(-1); break;
        case Button::Down: s.move(1); break;
        case Button::Left: s.column = 0; break;
        case Button::Right: if (item) s.column = State::columns(*item) - 1; break;
        case Button::Accept: s.activate(); break;
        case Button::Erase: s.erase(); break;
        case Button::Back:
            if (s.results || !s.query.empty()) { s.query.clear(); s.results.reset(); s.build(); }
            else s.closed = true;
            break;
        case Button::Exit: break;
        }
    }

    void Panel::type(wchar_t character) {
        if (character < 32 || character == 127 || !state->menu.empty()) return;
        state->focus = L"search";
        state->column = 0;
        state->follow_focus = true;
        state->append(character);
    }

    void Panel::point(float x, float y) {
        auto& s = *state;
        for (auto target = s.targets.rbegin(); target != s.targets.rend(); ++target) {
            if (!inside(target->area, x, y)) continue;
            if (target->key == L"#key") {
                const int row = target->column / 16, column = target->column % 16;
                if (row == s.key_row && column == s.key_column) return;
                s.key_row = row;
                s.key_column = column;
            }
            else if (target->key == L"#menu") {
                if (s.menu_item == target->column) return;
                s.menu_item = target->column;
            }
            else {
                if (!s.menu.empty() || s.keyboard || (s.focus == target->key && s.column == target->column)) return;
                s.focus = target->key;
                s.column = target->column;
            }
            s.changed = true;
            return;
        }
    }

    void Panel::click(float x, float y) {
        auto& s = *state;
        s.changed = true;
        for (auto target = s.targets.rbegin(); target != s.targets.rend(); ++target) {
            if (!inside(target->area, x, y)) continue;
            if (target->key == L"#key" || target->key == L"#menu") {
                point(x, y);
                press(Button::Accept);
            }
            else if (target->key == L"#back") {
                press(Button::Back);
            }
            else if (target->key == L"#exit") {
                s.closed = true;
            }
            else if (!s.menu.empty()) {
                s.menu.clear();
            }
            else if (!s.keyboard) {
                s.focus = target->key;
                s.column = target->column;
                if (target->key != L"search" || target->column) s.activate();
            }
            return;
        }
        if (!s.menu.empty()) s.menu.clear();
        else if (x >= PanelWidth) s.closed = true;
    }

    void Panel::scroll(float amount) {
        state->offset = std::max(0.0f, state->offset - amount);
        state->changed = true;
    }

    void Panel::draw(ID2D1RenderTarget& target, IDWriteFactory& writer) {
        auto& s = *state;
        s.changed = false;
        s.targets.clear();
        if (!s.fonts) s.fonts = load_fonts(writer, s.session->fonts);
        Canvas canvas(target, writer, *s.fonts);
        target.Clear(D2D1::ColorF(Background));

        const auto now = Clock::now();
        const float dt = s.drawn.time_since_epoch().count()
            ? std::clamp(std::chrono::duration<float>(now - s.drawn).count(), 0.0f, 0.05f) : 0;
        s.drawn = now;
        s.frame_dt = dt;
        s.motion = false;
        s.opened = std::min(1.0f, s.opened + (dt > 0 ? dt / 0.17f : 0.0f));
        const float t = 1 - s.opened, ease = 1 - t * t * t;

        winrt::com_ptr<ID2D1Layer> fade;
        D2D1_MATRIX_3X2_F base;
        target.GetTransform(&base);
        const bool entering = s.opened < 1.0f;
        if (entering) {
            target.SetTransform(D2D1::Matrix3x2F::Translation((1 - ease) * 22, 0) * base);
            target.CreateLayer(nullptr, fade.put());
            target.PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::IdentityMatrix(), ease), fade.get());
        }

        canvas.headline(s.session->server_name, 27, 52, 36);
        if (!s.session->server_version.empty()) {
            const std::wstring tag = L"server " + s.session->server_version;
            canvas.write(tag, PanelWidth - 24 - canvas.measure(tag, 16, DWRITE_FONT_WEIGHT_NORMAL), 44, 16, Muted);
        }
        canvas.fill({ 4, 86, PanelWidth, 87.5f }, Line);
        canvas.write(L"My party", 27, 116, 23, White, DWRITE_FONT_WEIGHT_BOLD);
        canvas.fill({ 148, 104, 285, 128 }, White, 4);
        canvas.boxed(L"Crossplay active", { 148, 104, 285, 128 }, 15.5f, Background, DWRITE_FONT_WEIGHT_BOLD);

        const bool search_focus = s.focus == L"search" && s.column == 0;
        const float search_glow = s.lift(L"search#0", search_focus);
        if (search_glow > 0.01f) canvas.outline({ 21, 162, 888, 240 }, Ring, 22, 3.5f, search_glow);
        canvas.fill({ 28, 169, 882, 233 }, Field, 16);
        canvas.outline({ 28, 169, 882, 233 }, mix(0x555555, 0xcfcfcf, search_glow), 16, 2);
        canvas.magnifier(62, 201);
        if (s.query.empty()) canvas.label(L"Search", 102, 169, 233, 23, Muted, DWRITE_FONT_WEIGHT_NORMAL);
        else canvas.label(s.query, 102, 169, 233, 23, White, DWRITE_FONT_WEIGHT_NORMAL);
        if (search_focus)
            canvas.fill({ 101 + canvas.measure(s.query, 23, DWRITE_FONT_WEIGHT_NORMAL), 187, 103 + canvas.measure(s.query, 23, DWRITE_FONT_WEIGHT_NORMAL), 216 }, White);
        const float options_glow = s.lift(L"search#1", s.focus == L"search" && s.column == 1);
        if (options_glow > 0.01f) {
            canvas.fill({ 894, 174, 938, 228 }, Raised, 12, options_glow);
            canvas.outline({ 896, 176, 936, 226 }, Ring, 12, 3, options_glow);
        }
        canvas.dots(916, 201);
        s.targets.push_back({ { 28, 169, 882, 233 }, L"search", 0 });
        s.targets.push_back({ { 896, 176, 936, 226 }, L"search", 1 });

        float total = 0, top_of_focus = 0, height_of_focus = 0;
        for (const auto& item : s.entries) {
            const float height = item.kind == Entry::Kind::Player || item.kind == Entry::Kind::Link ? PlayerHeight
                : item.kind == Entry::Kind::Search ? 0 : HeaderHeight;
            if (item.key == s.focus) { top_of_focus = total; height_of_focus = height; }
            total += height;
        }
        const float view = ListBottom - ListTop;
        if (s.follow_focus) {
            s.offset = std::min(s.offset, top_of_focus);
            s.offset = std::max(s.offset, top_of_focus + height_of_focus - view);
            s.follow_focus = false;
        }
        s.offset = std::clamp(s.offset, 0.0f, std::max(0.0f, total - view));
        if (!s.offset_ready) { s.shown_offset = s.offset; s.offset_ready = true; }
        else s.shown_offset += (s.offset - s.shown_offset) * std::min(1.0f, dt * 15.0f);
        if (std::abs(s.shown_offset - s.offset) < 0.4f) s.shown_offset = s.offset;

        D2D1_RECT_F menu_anchor{};
        if (s.menu == L"search") menu_anchor = { 896, 176, 936, 226 };
        target.PushAxisAlignedClip({ 0, ListTop, PanelWidth, ListBottom }, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float y = ListTop - s.shown_offset;
        auto hit = [&](D2D1_RECT_F area, const std::wstring& key, int column) {
            area.top = std::max(area.top, ListTop);
            area.bottom = std::min(area.bottom, ListBottom);
            if (area.bottom > area.top) s.targets.push_back({ area, key, column });
            };
        for (const auto& item : s.entries) {
            const bool focused = item.key == s.focus;
            if (item.kind == Entry::Kind::Note) {
                canvas.write(item.title, 100, y + 34, 21, Muted);
                y += HeaderHeight;
            }
            else if (item.kind == Entry::Kind::Header) {
                const float middle = y + 34;
                const float glow = s.lift(item.key + L"#0", focused);
                const D2D1_RECT_F pill{ 44, y + 6, PanelWidth - 34, y + HeaderHeight - 6 };
                if (glow > 0.01f) canvas.fill(pill, Raised, 12, glow * 0.9f);
                canvas.chevron(65, middle, !s.collapsed.count(item.key));
                canvas.write(item.title, 100, middle, 23, White, DWRITE_FONT_WEIGHT_BOLD);
                const float badge = 100 + canvas.measure(item.title, 23, DWRITE_FONT_WEIGHT_BOLD) + 16;
                const auto count = std::to_wstring(item.count);
                const float width = std::max(22.0f, canvas.measure(count, 18, DWRITE_FONT_WEIGHT_BOLD) + 12);
                canvas.fill({ badge, middle - 14, badge + width, middle + 14 }, 0x3a3a3a, 5);
                canvas.boxed(count, { badge, middle - 14, badge + width, middle + 14 }, 18, White, DWRITE_FONT_WEIGHT_BOLD);
                if (glow > 0.01f) canvas.outline(pill, Ring, 12, 3, glow);
                hit({ 40, y, PanelWidth - 30, y + HeaderHeight }, item.key, 0);
                y += HeaderHeight;
            }
            else if (item.kind == Entry::Kind::Link) {
                const float middle = y + PlayerHeight / 2;
                const float glow = s.lift(item.key + L"#0", focused);
                if (glow > 0.01f) canvas.fill({ 40, y + 8, 940, y + PlayerHeight - 8 }, Raised, 16, glow * 0.55f);
                hit({ 40, y, 940, y + PlayerHeight }, item.key, 0);
                const UINT32 tint = brand(item.title);
                const D2D1_RECT_F tile{ 56, middle - 32, 120, middle + 32 };
                canvas.fill(tile, tint, 18);
                canvas.boxed(item.title.substr(0, 1), tile, 30, White, DWRITE_FONT_WEIGHT_BOLD);
                canvas.label(item.title, 148, middle - 32, middle, 23, White, DWRITE_FONT_WEIGHT_BOLD);
                canvas.label(item.status, 148, middle, middle + 30, 18, Muted, DWRITE_FONT_WEIGHT_NORMAL);
                const D2D1_RECT_F button{ 700, middle - 32, 876, middle + 32 };
                const float press = s.flash(item.key + L"#btn");
                if (glow > 0.01f || press > 0)
                    canvas.fill(button, mix(Raised, tint, press), 32, std::max(glow * 0.5f, press));
                canvas.outline(button, mix(0x6a6a6a, White, std::max(glow, press)), 32, 2);
                const float words = canvas.measure(item.primary->label, 22, DWRITE_FONT_WEIGHT_BOLD);
                const float start = (button.left + button.right - words - 26) / 2;
                canvas.label(item.primary->label, start, button.top, button.bottom, 22, White, DWRITE_FONT_WEIGHT_BOLD);
                canvas.outward(start + words + 20, middle, White);
                hit(button, item.key, 0);
                y += PlayerHeight;
            }
            else if (item.kind == Entry::Kind::Player) {
                const float middle = y + PlayerHeight / 2;
                hit({ 40, y, 940, y + PlayerHeight }, item.key, 0);
                const float row_glow = s.lift(item.key + L"#row", focused);
                if (row_glow > 0.01f) canvas.fill({ 40, y + 8, 940, y + PlayerHeight - 8 }, Raised, 16, row_glow * 0.55f);
                canvas.avatar(88, middle, item.online);
                canvas.swirl(156, middle - 25);
                canvas.write(item.title, 173, middle - 25, 22, White);
                canvas.gamepad(156, middle + 2, 0.9f, 0xc4c4c4, Background);
                canvas.write(item.title, 173, middle + 3, 20, 0xc4c4c4);
                canvas.write(item.status, 148, middle + 29, 18, item.online ? Green : Muted);
                const int dots_column = item.primary ? 1 : 0;
                if (item.primary) {
                    const D2D1_RECT_F button{ 683, middle - 36, 860, middle + 36 };
                    const float glow = s.lift(item.key + L"#btn-glow", focused && s.column == 0);
                    const float press = s.flash(item.key + L"#btn");
                    if (glow > 0.01f)
                        canvas.outline({ button.left - 7, button.top - 7, button.right + 7, button.bottom + 7 }, Ring, 43, 3.5f, glow);
                    canvas.fill(button, mix(mix(Blue, 0x3d93ff, glow), White, press), 36);
                    const bool invite = item.primary->operation == L"party/invite";
                    if (invite) {
                        const float words = canvas.measure(item.primary->label, 23, DWRITE_FONT_WEIGHT_BOLD);
                        const float start = (button.left + button.right - words - 40) / 2;
                        canvas.gamepad(start + 13, middle, 1.2f, White, Blue);
                        canvas.label(item.primary->label, start + 40, button.top, button.bottom, 23, White, DWRITE_FONT_WEIGHT_BOLD);
                    }
                    else {
                        canvas.boxed(item.primary->label, button, 23, White, DWRITE_FONT_WEIGHT_BOLD);
                    }
                    hit(button, item.key, 0);
                }
                if (!item.more.empty()) {
                    const D2D1_RECT_F dots{ 872, middle - 26, 912, middle + 26 };
                    const float glow = s.lift(item.key + L"#dots", focused && s.column == dots_column);
                    if (glow > 0.01f) { canvas.fill(dots, Raised, 12, glow); canvas.outline(dots, Ring, 12, 3, glow); }
                    canvas.dots(892, middle);
                    hit(dots, item.key, dots_column);
                    if (s.menu == item.key) menu_anchor = dots;
                }
                if (focused && !item.primary)
                    canvas.outline({ 40, y + 8, 940, y + PlayerHeight - 8 }, Ring, 14, 3, row_glow);
                y += PlayerHeight;
            }
        }
        target.PopAxisAlignedClip();

        canvas.fill({ 4, 940, PanelWidth, 941.5f }, Line);
        if (!s.message.empty()) canvas.write(s.message, 28, 970, 19, Muted);
        float right = 948;
        auto footer = [&](Button button, const wchar_t* label, const wchar_t* key) {
            const float next = prompt(canvas, right, s.device, button, label);
            if (*key) s.targets.push_back({ { next + 28, 950, right, 990 }, key, 0 });
            right = next;
            };
        if (s.keyboard) {
            footer(Button::Exit, L"Space", L"");
            footer(Button::Erase, L"Delete", L"");
        }
        else {
            footer(Button::Exit, L"Exit", L"#exit");
        }
        footer(Button::Back, L"Back", L"#back");
        footer(Button::Accept, L"Select", L"");

        if (s.keyboard) {
            canvas.fill({ 20, 560, 944, 928 }, 0x1a1a1a, 18);
            canvas.outline({ 20, 560, 944, 928 }, Line, 18, 2);
            for (int row = 0; row < static_cast<int>(std::size(Keys)); ++row) {
                const int count = static_cast<int>(Keys[row].size());
                const float width = 896.0f / count, top = 574.0f + row * 69;
                for (int column = 0; column < count; ++column) {
                    const D2D1_RECT_F key{ 34 + column * width + 4, top, 34 + (column + 1) * width - 4, top + 60 };
                    const bool chosen = row == s.key_row && column == s.key_column;
                    canvas.fill(key, chosen ? Blue : Raised, 10);
                    if (chosen) canvas.outline(key, Ring, 10, 3);
                    auto cap = Keys[row][column];
                    if (s.capitals && cap.size() == 1) cap[0] = towupper(cap[0]);
                    canvas.boxed(cap, key, 24, White);
                    s.targets.push_back({ key, L"#key", row * 16 + column });
                }
            }
        }

        if (!s.menu.empty()) {
            const auto list = s.options(s.menu);
            const float height = list.size() * 56.0f + 16;
            const float top = std::min(menu_anchor.bottom + 4, ListBottom - height);
            const D2D1_RECT_F box{ 596, top, 920, top + height };
            canvas.fill(box, Raised, 14);
            canvas.outline(box, 0x4a4a4a, 14, 1.5f);
            for (size_t i = 0; i < list.size(); ++i) {
                const D2D1_RECT_F row{ box.left + 8, top + 8 + i * 56, box.right - 8, top + 8 + (i + 1) * 56 };
                const float glow = s.lift(L"menu#" + std::to_wstring(i), static_cast<int>(i) == s.menu_item);
                if (glow > 0.01f) {
                    canvas.fill(row, 0x3a3a3a, 10, glow);
                    canvas.outline(row, Ring, 10, 3, glow);
                }
                canvas.label(list[i].label, row.left + 18, row.top, row.bottom, 21, White, DWRITE_FONT_WEIGHT_NORMAL);
                s.targets.push_back({ row, L"#menu", static_cast<int>(i) });
            }
        }

        if (entering) {
            target.PopLayer();
            target.SetTransform(base);
        }
        for (auto it = s.glow.begin(); it != s.glow.end();)
            it = it->second == 0 ? s.glow.erase(it) : std::next(it);
        s.animating = s.opened < 1.0f || s.shown_offset != s.offset || s.motion;
    }
}
