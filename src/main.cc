// Calendar.xapp — the user's events.
//
// Month, week and day views; click a day for its events. An event has a title, a day and
// times (or all of the day), a place, notes and a reminder, and can repeat daily, weekly,
// monthly or yearly; of one that repeats, a single day or all of them can be changed or
// deleted. The birthdays of people in Contacts are shown too.
//
// Calendar files (.ics) are imported (picked, or dropped here) and exported. The compositor
// keeps the events (com.freebsdx.Calendar) and gives the reminders, whether this is open or not.

#include "xkit/widget.h"
#include "xkit/clock_text.h"
#include "xkit/application.h"
#include "xkit/dialog.h"
#include "xkit/file_dialog.h"
#include "xkit/text_call.h"
#include "xkit/toast.h"
#include "xkit/translator.h"
#include "xkit/xbus_client.h"
#include "shared/personal_data.h"
#include "shared/protocol.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <ctime>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include "shared/icons.h"

using namespace fbx::xkit;
using namespace fbx::shared;
using personal::dateOf;
using personal::dayOf;
using personal::Event;
using personal::kNoDay;
using personal::Repeat;
using personal::weekdayOf;

namespace {

constexpr const char* kService = "com.freebsdx.Calendar";
constexpr const char* kMonthNames[] = {"", "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
constexpr const char* kDayAbbr[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
// Buttons by what they do (docs/DESIGN.md): the main one the accent's fill, a plain one
// raised, deleting the danger fill. Colours are the theme's roles, so light mode is light.
constexpr ThemeRole kGreen = ThemeRole::AccentFill, kGrey = ThemeRole::SurfaceRaised, kBlue = ThemeRole::AccentFill,
                    kRed = ThemeRole::DangerFill;
// An event's kind: its own colour (a category, not the accent), as a dot and as a tint.
constexpr Color kBirthday{0.90f, 0.55f, 0.75f, 1.0f}, kEvent{0.40f, 0.75f, 0.40f, 1.0f};

using Widgets = std::vector<std::shared_ptr<Widget>>;

// An event on one of its days: one that repeats is there for each of them.
struct OnDay {
    int   day;
    Event event;
};

int today() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    return dayOf(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

std::string clockText(int minutes) {
    return fbx::xkit::clockText(minutes, XApplication::hour12());
}
// "09:30", "9 30", "2:30 PM" or just "9"; false if it's none.
bool readClock(const std::string& t, int& minutes) {
    const auto read = fbx::xkit::clockFrom(t);
    if (read) minutes = *read;
    return read.has_value();
}
// (-1: as it starts)
std::string reminderText(int minutes) {
    using fbx::xkit::tr;
    const auto n = [](int v, const char* unit) {
        return fbx::xkit::trf(std::string("{0} ") + unit + (v == 1 ? "" : "s") + " before", {std::to_string(v)});
    };
    return minutes < 0 ? tr("At the time of the event") : !minutes ? tr("None") : minutes % 10080 == 0 ? n(minutes / 10080, "week") : minutes % 1440 == 0 ? n(minutes / 1440, "day")
         : minutes % 60 == 0 ? n(minutes / 60, "hour") : n(minutes, "minute");
}

// How an event repeats, in the desktop's language ("Every week on Sat and Sun"; 매주 토, 일요일).
std::string repeatShown(const Event& e) {
    if (!fbx::xkit::korean() || e.repeat == Repeat::Never) return personal::repeatText(e);
    static constexpr const char* kDay[] = {"일", "월", "화", "수", "목", "금", "토"};
    static constexpr const char* kUnit[] = {"", "일", "주", "개월", "년"};
    static constexpr const char* kEach[] = {"", "매일", "매주", "매월", "매년"};
    const int u = static_cast<int>(e.repeat);
    std::string s = e.every > 1 ? std::to_string(e.every) + kUnit[u] + "마다" : kEach[u];
    if (e.repeat == Repeat::Weekly && e.weekdays) {
        std::string on;
        for (int i = 1; i <= 7; ++i) if (e.weekdays >> (i % 7) & 1) on += (on.empty() ? "" : ", ") + std::string(kDay[i % 7]);
        s += " " + on + "요일";
    }
    if (e.repeat == Repeat::Monthly && e.nth) {
        static constexpr const char* kNth[] = {"마지막", "", "첫째", "둘째", "셋째", "넷째", "다섯째"};
        s += std::string(" ") + kNth[e.nth + 1] + " " + kDay[weekdayOf(e.day)] + "요일";
    }
    if (e.until != kNoDay) s += ", " + personal::dayText(e.until) + "까지";
    return s;
}

std::shared_ptr<TextWidget> label(const std::string& text, float size, Color color) {
    auto t = std::make_shared<TextWidget>(fbx::xkit::tr(text), size);   // (in the desktop's language)
    t->setColor(color);
    return t;
}
std::shared_ptr<TextWidget> label(const std::string& text, float size, ThemeRole role) {
    auto t = std::make_shared<TextWidget>(fbx::xkit::tr(text), size);
    t->setColor(role);
    return t;
}
// What the user wrote, as they wrote it: an event called "Home" isn't the program's word.
std::shared_ptr<TextWidget> written(const std::string& text, float size) {
    auto t = std::make_shared<TextWidget>(text, size);
    t->setColor(ThemeRole::Text);
    return t;
}
// (Whose birthday it is comes in English.)
std::string titleOf(const Event& e) {
    static constexpr std::string_view kIts = "'s birthday";
    return e.birthday && e.title.ends_with(kIts) ? fbx::xkit::trf("{0}'s birthday", {e.title.substr(0, e.title.size() - kIts.size())}) : e.title;
}
std::shared_ptr<ButtonWidget> button(const std::string& text, ThemeRole fill, std::function<void()> done) {
    auto words = std::make_shared<TextWidget>(fbx::xkit::tr(text), textSize(TextRole::Body));
    words->setColor(fill == ThemeRole::AccentFill ? ThemeRole::OnAccent : fill == ThemeRole::DangerFill ? ThemeRole::OnDanger : ThemeRole::Text);
    auto b = std::make_shared<ButtonWidget>(words, std::move(done));
    b->setBackgroundColor(fill);
    b->setBorderRadius(radius::control);
    b->setPadding(6.0f);
    return b;
}
// One of seven equal columns, whatever is in it.
template <typename W>
std::shared_ptr<W> column(std::shared_ptr<W> w) {
    w->setFlexGrow(1.0f);
    w->setFlexBasis(0.0f);
    return w;
}

class Calendar {
public:
    std::shared_ptr<Widget> build() {
        day_ = today();
        title_ = label("", textSize(TextRole::Subtitle), ThemeRole::Text);
        title_->setFlexGrow(1.0f);
        auto prev = button(" " ICON_ARROW_LEFT " ", ThemeRole::SurfaceRaised, [this] { step(-1); });
        auto next = button(" " ICON_ARROW_RIGHT " ", ThemeRole::SurfaceRaised, [this] { step(1); });
        prev->setAccessibilityLabel(fbx::xkit::tr("Previous"));
        next->setAccessibilityLabel(fbx::xkit::tr("Next"));
        auto toolbar = std::make_shared<FlexRow>(Widgets{
            prev, next, std::make_shared<Spacer>(4, 0), title_, std::make_shared<Spacer>(4, 0),
            button("Month", kGrey, [this] { show(View::Month); }), button("Week", kGrey, [this] { show(View::Week); }),
            button("Day", kGrey, [this] { show(View::Day); }), std::make_shared<Spacer>(8, 0), button("+ Event", kGreen, [this] { add(); })});
        toolbar->setCrossAxisAlignment(CrossAxisAlignment::Center);
        toolbar->setPadding(6.0f);
        toolbar->setGap(4.0f);
        toolbar->setBackgroundColor(ThemeRole::Surface);
        toolbar->setFixedSize(0.0f, 44.0f);   // (no flex-grow: it would take a share of the window's height)

        status_ = label("", textSize(TextRole::Caption), ThemeRole::Success);
        auto files = std::make_shared<FlexRow>(Widgets{button("Import .ics…", ThemeRole::SurfaceRaised, [this] { pickToImport(); }),
                                                       button("Export .ics…", ThemeRole::SurfaceRaised, [this] { exportAll(); }), status_});
        files->setCrossAxisAlignment(CrossAxisAlignment::Center);
        files->setPadding(4.0f);
        files->setGap(8.0f);
        files->setBackgroundColor(ThemeRole::Background);
        files->setFixedSize(0.0f, 36.0f);

        content_ = std::make_shared<FlexColumn>();
        content_->setFlexGrow(1.0f);
        content_->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        content_->setBackgroundColor(ThemeRole::Background);
        auto root = std::make_shared<FlexColumn>(Widgets{toolbar, std::make_shared<DividerWidget>(1.0f), files, std::make_shared<DividerWidget>(0.5f), content_});
        root->setGap(0.0f);
        root->setBackgroundColor(ThemeRole::Background);
        rebuild();
        // (Said before the window is there: from then on the desktop asks.)
        XApplication::setOnCloseRequest([this] { leaveForm([] { XApplication::closeWindow(); }); });
        return root;
    }

    void start(XBusClient& xbus, const std::string& what) {
        XApplication::setTitle(fbx::xkit::tr("Calendar"));
        const auto show = [this](const std::string& w) {            // "event:12@2026-12-16": that day; or a calendar file
            if (w.starts_with('/')) return offer(w);
            const size_t at = w.find('@');
            const int day = w.starts_with("event:") && at != std::string::npos ? personal::dayFrom(std::string_view(w).substr(at + 1)) : kNoDay;
            if (day == kNoDay) return;
            if (writing_) status_->setText(fbx::xkit::tr("Save or cancel the event first."));
            else openDay(day);
        };
        XApplication::setOnOpen(show);
        show(what);
        xbus.OnBroadcast([this](const XBusMessage& m) {
            const auto is = [&m](const char* service, auto op) { return std::strcmp(m.service_name_, service) == 0 && m.opcode_ == static_cast<uint32_t>(op); };
            if (is(kService, CalendarOpcode::Changed) || is("com.freebsdx.Contacts", ContactsOpcode::ContactChanged)) load();
        });
        XApplication::setOnDrop("text/uri-list", [this](float, float, const std::string& uri) {
            std::string path = uri.substr(0, uri.find_first_of("\r\n"));
            if (path.starts_with("file://")) path = path.substr(7);
            if (isIcs(path)) import(XApplication::takeDroppedFile(), path);
            else status_->setText(fbx::xkit::tr("Drop a calendar file (.ics) here."));
        });
        // Past midnight the new day is today, and shown if the old one was.
        XApplication::setOnFrame([this] {
            const int now = today();
            if (now == drawn_ || writing_) return;
            if (day_ == drawn_) day_ = now;
            rebuild();
            load();
        });
        load();
    }

private:
    enum class View { Month, Week, Day };

    // ── Which days ──────────────────────────────────────────────────────────
    void step(int by) { leaveForm([this, by] { stepped(by); }); }
    void stepped(int by) {
        const auto d = dateOf(day_);
        if (view_ == View::Day) day_ += by;
        else if (view_ == View::Week) day_ += 7 * by;
        else {
            const int m = d.year * 12 + d.month - 1 + by;
            day_ = dayOf(m / 12, m % 12 + 1, 1);
        }
        rebuild();
        load();
    }
    void show(View v) { leaveForm([this, v] { shown(v); }); }
    void shown(View v) {
        view_ = v;
        rebuild();
        load();
    }
    void openDay(int day) {
        leaveForm([this, day] {
            day_ = day;
            shown(View::Day);
        });
    }

    // The events of the month shown, and of a week before and after it.
    void load() {
        const auto d = dateOf(day_);
        const int first = dayOf(d.year, d.month, 1);
        // (Answers come in order, so the last one is for the days shown now.)
        callWithText<CalendarSaved>(kService, CalendarOpcode::EventsIn, CalendarDays{first - 7, first + personal::daysIn(d.year, d.month) + 6, {}}, "",
                                    [this](const CalendarSaved&, const std::string& text) {
            events_.clear();
            for (const auto& f : personal::readRecords(text)) {
                OnDay o{kNoDay, personal::eventFrom(f)};
                for (const auto& [k, v] : f) if (k == "on") o.day = personal::dayFrom(v);
                std::erase_if(o.event.other, [](const auto& kv) { return kv.first == "on"; });
                if (o.day != kNoDay) events_.push_back(std::move(o));
            }
            if (!writing_) rebuild();
        });
    }

    // ── The views ───────────────────────────────────────────────────────────
    void rebuild() {
        writing_ = false;
        drawn_ = today();
        const auto d = dateOf(day_);
        title_->setText(fbx::xkit::korean() ? std::to_string(d.year) + "년 " + std::to_string(d.month) + "월" + (view_ == View::Day ? " " + std::to_string(d.day) + "일" : "")
                                             : std::string(kMonthNames[d.month]) + " " + (view_ == View::Day ? std::to_string(d.day) + ", " : "") + std::to_string(d.year));
        content_->clearChildren();
        if (view_ == View::Month) showMonth();
        else if (view_ == View::Week) showWeek();
        else showDay();
    }

    void showMonth() {
        auto names = std::make_shared<FlexRow>();
        names->setGap(1.0f);
        for (const char* n : kDayAbbr) {
            auto cell = std::make_shared<FlexColumn>(Widgets{label(n, textSize(TextRole::Caption), ThemeRole::TextSecondary)});
            cell->setCrossAxisAlignment(CrossAxisAlignment::Center);
            cell->setPadding(4.0f);
            names->addChild(column(cell));
        }
        names->setBackgroundColor(ThemeRole::Surface);
        content_->addChild(names);
        content_->addChild(std::make_shared<DividerWidget>());

        const auto d = dateOf(day_);
        const int first = dayOf(d.year, d.month, 1), days = personal::daysIn(d.year, d.month), now = today();
        std::shared_ptr<FlexRow> week;
        for (int cell = 0, before = weekdayOf(first); cell < (before + days + 6) / 7 * 7; ++cell) {
            if (cell % 7 == 0) {
                week = std::make_shared<FlexRow>();
                week->setFlexGrow(1.0f);
                week->setGap(1.0f);
                week->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
                content_->addChild(week);
                content_->addChild(std::make_shared<DividerWidget>(0.5f));
            }
            const int day = first + cell - before;
            if (day < first || day >= first + days) {
                week->addChild(column(std::make_shared<FlexColumn>()));
                continue;
            }
            int many = 0, birthdays = 0;
            for (const OnDay& o : events_) if (o.day == day) { ++many; birthdays += o.event.birthday; }
            // Up to three dots, then how many more.
            auto dots = std::make_shared<FlexRow>();
            for (int i = 0; i < std::min(many, 3); ++i)
                dots->addChild(label("•", textSize(TextRole::Caption), i < birthdays ? kBirthday : kEvent));
            if (many > 3) dots->addChild(label("+" + std::to_string(many - 3), textSize(TextRole::Caption), ThemeRole::TextSecondary));
            auto inside = std::make_shared<FlexColumn>(Widgets{
                label(std::to_string(day - first + 1), textSize(TextRole::Body), day == now ? ThemeRole::AccentText : ThemeRole::Text), dots});
            inside->setPadding(4.0f);
            inside->setFlexGrow(1.0f);
            auto b = std::make_shared<ButtonWidget>(inside, [this, day] { openDay(day); });
            b->setBackgroundColor(day == now ? ThemeRole::AccentSubtle : ThemeRole::Surface);
            b->setAccessibilityLabel((fbx::xkit::korean() ? std::to_string(d.month) + "월 " + std::to_string(day - first + 1) + "일" : std::string(kMonthNames[d.month]) + " " + std::to_string(day - first + 1))
                                    + (many ? ", " + fbx::xkit::trf(many == 1 ? "{0} event" : "{0} events", {std::to_string(many)}) : ""));
            week->addChild(column(b));
        }
    }

    // What's in a week's cell: the first event's title, and how many more.
    std::shared_ptr<ButtonWidget> weekCell(int day, const std::function<bool(const Event&)>& in) {
        std::string text;
        int many = 0;
        for (const OnDay& o : events_) if (o.day == day && in(o.event) && ++many == 1) text = personal::cut(titleOf(o.event), 14);
        if (many > 1) text += " +" + std::to_string(many - 1);
        auto b = std::make_shared<ButtonWidget>(written(text, textSize(TextRole::Caption)), [this, day] { openDay(day); });
        if (many) b->setBackgroundColor(withAlpha(kEvent, 0.25f)); else b->setBackgroundColor(ThemeRole::Surface);
        return column(b);
    }

    void showWeek() {
        const int sunday = day_ - weekdayOf(day_);
        auto names = std::make_shared<FlexRow>(Widgets{std::make_shared<ContainerWidget>(40.0f, 0.0f, nullptr)});
        for (int i = 0; i < 7; ++i) {
            auto l = label(fbx::xkit::korean() ? std::to_string(dateOf(sunday + i).day) + " " + fbx::xkit::tr(kDayAbbr[i]) : std::string(kDayAbbr[i]) + " " + std::to_string(dateOf(sunday + i).day), 11.0f,
                           sunday + i == today() ? ThemeRole::AccentText : ThemeRole::TextSecondary);
            names->addChild(column(l));
        }
        names->setBackgroundColor(ThemeRole::Surface);
        names->setPadding(4.0f);
        content_->addChild(names);
        content_->addChild(std::make_shared<DividerWidget>());

        auto hours = std::make_shared<FlexColumn>();
        const auto line = [&](const std::string& what, const std::function<bool(const Event&)>& in) {
            auto l = label(what, textSize(TextRole::Caption), ThemeRole::TextSecondary);
            l->setFixedSize(40.0f, 0.0f);
            auto row = std::make_shared<FlexRow>(Widgets{l});
            for (int i = 0; i < 7; ++i) {
                row->addChild(std::make_shared<DividerWidget>());
                row->addChild(weekCell(sunday + i, in));
            }
            row->setFixedSize(0.0f, 28.0f);
            hours->addChild(row);
            hours->addChild(std::make_shared<DividerWidget>(0.5f));
        };
        const bool some = std::any_of(events_.begin(), events_.end(), [&](const OnDay& o) { return o.event.all_day && o.day >= sunday && o.day < sunday + 7; });
        if (some) line("All day", [](const Event& e) { return e.all_day; });
        for (int h = 0; h < 24; ++h)
            line(fbx::xkit::korean() ? std::string(h < 12 ? "오전 " : "오후 ") + std::to_string(h % 12 ? h % 12 : 12) + "시" : std::to_string(h % 12 ? h % 12 : 12) + (h < 12 ? " AM" : " PM"), [h](const Event& e) { return !e.all_day && e.start / 60 == h; });
        auto scroll = std::make_shared<ScrollViewWidget>(hours);
        scroll->setFlexGrow(1.0f);
        content_->addChild(scroll);
    }

    void showDay() {
        auto col = std::make_shared<FlexColumn>();
        col->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        col->setPadding(12.0f);
        col->setGap(4.0f);
        bool any = false;
        for (const OnDay& o : events_) {                  // (they come sorted)
            if (o.day != day_) continue;
            any = true;
            const Event& e = o.event;
            auto when = label(e.all_day ? "All day" : clockText(e.start) + "–" + clockText(e.end), textSize(TextRole::Caption), ThemeRole::TextSecondary);
            when->setFixedSize(XApplication::hour12() ? 124.0f : 90.0f, 0.0f);
            auto name = written(e.birthday ? ICON_CAKE " " + titleOf(e) : e.title, textSize(TextRole::Body));
            name->setFlexGrow(1.0f);
            auto row = std::make_shared<FlexRow>(Widgets{when, name});
            if (!e.birthday) {                             // (that one is changed in Contacts)
                row->addChild(button(" " + fbx::xkit::tr("Edit") + " ", kGrey, [this, o] { edit(o); }));
                auto del = button(" " ICON_CLOSE " ", kRed, [this, o] { askToDelete(o); });
                del->setAccessibilityLabel(fbx::xkit::trf("Delete {0}", {e.title}));
                row->addChild(del);
            }
            row->setCrossAxisAlignment(CrossAxisAlignment::Center);
            row->setPadding(8.0f);
            row->setGap(8.0f);
            auto block = std::make_shared<FlexColumn>(Widgets{row});
            block->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
            block->setBackgroundColor(withAlpha(e.birthday ? kBirthday : kEvent, 0.22f));
            block->setBorderRadius(radius::control);
            block->setGap(2.0f);
            const auto more = [&](const std::string& text) {
                std::istringstream lines(text);
                int n = 0;
                for (std::string s; std::getline(lines, s);) {
                    if (++n > 12) { block->addChild(label("  …", textSize(TextRole::Caption), ThemeRole::TextSecondary)); break; }
                    block->addChild(label("  " + s, textSize(TextRole::Caption), ThemeRole::TextSecondary));
                }
            };
            if (!e.place.empty()) more(ICON_PLACE " " + e.place);
            if (e.repeat != Repeat::Never && !e.birthday) more(ICON_REFRESH " " + repeatShown(e));
            if (personal::reminds(e)) more(fbx::xkit::tr("Reminder:") + " " + reminderText(e.remind_at_start ? -1 : e.reminder));
            more(e.notes);
            if (block->children().size() > 1) block->addChild(std::make_shared<Spacer>(0, 6));
            col->addChild(block);
            col->addChild(std::make_shared<Spacer>(0, 4));
        }
        if (!any) {
            auto none = label(day_ == today() ? "No events today" : "No events on this day", textSize(TextRole::Body), ThemeRole::TextSecondary);
            none->setPadding(16.0f);
            col->addChild(none);
        }
        auto more = button("+ Add Event", kGreen, [this] { add(); });
        more->setPadding(10.0f);
        col->addChild(std::make_shared<Spacer>(0, 12));
        col->addChild(std::make_shared<FlexRow>(Widgets{more}));
        auto scroll = std::make_shared<ScrollViewWidget>(col);
        scroll->setFlexGrow(1.0f);
        content_->addChild(scroll);
    }

    // ── Writing one ─────────────────────────────────────────────────────────
    void add() {
        leaveForm([this] {
            Event e;
            e.day = day_;
            showForm(e, day_, false);
        });
    }

    void edit(const OnDay& o) {
        if (o.event.repeat == Repeat::Never) return showForm(o.event, o.day, false);
        Dialog::show("Change which?", "This event repeats. The others stay as they are if you change only this one.",
                     {{"Cancel", nullptr, false}, {"All of them", [this, o] { showForm(o.event, o.day, false); }, false},
                      {"Only this one", [this, o] { showForm(o.event, o.day, true); }, true}});
    }

    void askToDelete(const OnDay& o) {
        const auto remove = [this, o](bool only) {
            callWithText<CalendarSaved>(kService, CalendarOpcode::DeleteEvent, CalendarChange{o.event.id, only ? 1u : 0u, o.day, {}}, "",
                                        [this](const CalendarSaved& r, const std::string&) {
                if (r.id_ && !r.ok_) status_->setText(fbx::xkit::tr("The change couldn't be saved. Is the disk full?"));
                load();
            });
        };
        const std::string name = "\"" + personal::cut(o.event.title, 60) + "\"";
        if (o.event.repeat == Repeat::Never) return (void)Dialog::confirm("Delete this event?", fbx::xkit::trf("{0} will be gone for good.", {name}), "Delete", [remove] { remove(false); });
        Dialog::show("Delete which?", fbx::xkit::trf("{0} repeats.", {name}), {{"Cancel", nullptr, false}, {"All of them", [remove] { remove(false); }, false},
                                                           {"Only this one", [remove] { remove(true); }, true}});
    }

    // What's in the form; what depends on what is put in and left out by arrange().
    struct Form {
        Event old;
        int   day = 0;
        bool  only = false;              // one day of a series: an event of its own
        bool  saving = false;            // asked for: pressed twice, it isn't two events
        std::shared_ptr<TextInputWidget> title, start, end, place;
        std::shared_ptr<MultilineTextInputWidget> notes;
        std::shared_ptr<DatePickerWidget> date, until;
        std::shared_ptr<SwitchWidget> all_day;
        std::shared_ptr<DropdownWidget> repeat, stop, reminder;
        std::vector<int> minutes;        // what the reminders to choose from are
        std::shared_ptr<FlexRow> when, again;
        std::shared_ptr<Widget> date_col, start_col, end_col, repeat_col, stop_col, until_col;
        std::shared_ptr<TextWidget> wrong;

        std::string as_opened;
        [[nodiscard]] std::string filled() const {      // all that's in it now
            std::string s;
            for (const std::string& t : {title->text(), start->text(), end->text(), place->text(), notes->text()}) s += t + '\x1f';
            for (const auto& p : {date, until}) if (p) { const Date d = p->value(); s += std::to_string(dayOf(d.year, d.month, d.day)) + ' '; }
            for (const auto& c : {repeat, stop, reminder}) if (c) s += std::to_string(c->selected()) + ' ';
            return s + (all_day->value() ? "1" : "0");
        }

        [[nodiscard]] bool special() const { return old.repeat != Repeat::Never && (old.every != 1 || old.weekdays || old.nth); }
        void arrange() const {
            const auto fill = [](const std::shared_ptr<FlexRow>& row, const Widgets& with) {
                if (row->children() == with) return;
                row->clearChildren();
                for (const auto& w : with) row->addChild(w);
            };
            fill(when, all_day->value() ? Widgets{date_col} : Widgets{date_col, start_col, end_col});
            if (!again) return;
            Widgets w{repeat_col};
            if (repeat->selected() > 0) w.push_back(stop_col);
            if (repeat->selected() > 0 && stop->selected() == 1) w.push_back(until_col);
            fill(again, w);
        }
    };

    // Before what would put something else in the form's place: what was typed there isn't
    // dropped without a word.
    void leaveForm(std::function<void()> then) {
        if (!writing_ || form_->filled() == form_->as_opened) return then();
        Dialog::confirm("Discard your changes?", "What you've written will be gone.", "Discard", std::move(then));
    }

    void showForm(const Event& old, int day, bool only) {
        writing_ = true;
        content_->clearChildren();
        auto f = std::make_shared<Form>();
        form_ = f;
        f->old = old;
        f->day = day;
        f->only = only;
        const std::weak_ptr<Form> weak = f;
        const auto arrange = [weak] { if (const auto form = weak.lock()) form->arrange(); };

        auto col = std::make_shared<FlexColumn>();
        col->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        col->setGap(14.0f);
        col->setPadding(20.0f);
        col->setBackgroundColor(ThemeRole::Surface);
        col->setFixedSize(520.0f, 0.0f);
        col->addChild(label(!old.id ? "New Event" : only ? "Edit Only This One" : old.repeat != Repeat::Never ? "Edit All of Them" : "Edit Event", textSize(TextRole::Subtitle), ThemeRole::Text));

        const auto field = [](const std::string& text, const std::shared_ptr<Widget>& what) {
            what->setAccessibilityLabel(fbx::xkit::tr(text));
            auto c = std::make_shared<FlexColumn>(Widgets{label(text, textSize(TextRole::Body), ThemeRole::TextSecondary), what});
            c->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
            c->setGap(3.0f);
            return c;
        };
        const auto row = [&] {
            auto r = std::make_shared<FlexRow>();
            r->setGap(12.0f);
            col->addChild(r);
            return r;
        };

        f->title = std::make_shared<TextInputWidget>(old.title);
        f->title->setAutofocus(true);
        col->addChild(field("Title", f->title));

        const auto date = [](int d) { const auto x = dateOf(d); return Date{x.year, x.month, x.day}; };
        f->date = std::make_shared<DatePickerWidget>(date(day));
        f->start = std::make_shared<TextInputWidget>(clockText(old.all_day ? 9 * 60 : old.start));
        f->end = std::make_shared<TextInputWidget>(clockText(old.all_day ? 10 * 60 : old.end));
        f->start->setFixedSize(110.0f, 32.0f);
        f->end->setFixedSize(110.0f, 32.0f);
        f->date_col = field("Date", f->date);
        f->start_col = field("Starts", f->start);
        f->end_col = field("Ends", f->end);
        f->when = row();
        f->all_day = std::make_shared<SwitchWidget>(old.all_day, [arrange](bool) { arrange(); });
        f->all_day->setAccessibilityLabel(fbx::xkit::tr("All day"));
        auto all_day = std::make_shared<FlexRow>(Widgets{f->all_day, label("All day", textSize(TextRole::Body), ThemeRole::TextSecondary)});
        all_day->setCrossAxisAlignment(CrossAxisAlignment::Center);
        all_day->setGap(8.0f);
        col->addChild(all_day);

        // The simple ways to repeat, and the one it has if that's another (from a file).
        if (!only) {
            std::vector<std::string> ways{"Never", "Every day", "Every week", "Every month", "Every year"};
        for (auto& w : ways) w = fbx::xkit::tr(w);
            int way = static_cast<int>(old.repeat);
            if (f->special()) {
                Event rule = old;
                rule.until = kNoDay;
                way = static_cast<int>(ways.size());
                ways.push_back(repeatShown(rule));
            }
            const bool ends = old.repeat != Repeat::Never && old.until != kNoDay;
            f->repeat = std::make_shared<DropdownWidget>(ways, way, [arrange](int) { arrange(); });
            f->stop = std::make_shared<DropdownWidget>(std::vector<std::string>{fbx::xkit::tr("No end"), fbx::xkit::tr("Until a day")}, ends ? 1 : 0, [arrange](int) { arrange(); });
            f->until = std::make_shared<DatePickerWidget>(date(ends ? old.until : day + 30));
            f->repeat_col = field("Repeats", f->repeat);
            f->stop_col = field("Until", f->stop);
            f->until_col = field("Last day", f->until);
            f->again = row();
        }

        f->place = std::make_shared<TextInputWidget>(old.place);
        col->addChild(field("Place", f->place));
        f->notes = std::make_shared<MultilineTextInputWidget>(old.notes);
        f->notes->setPadding(8.0f);
        f->notes->setFontSize(textSize(TextRole::Subtitle));
        f->notes->setBackgroundColor(ThemeRole::Background);
        auto notes = std::make_shared<ScrollViewWidget>(f->notes);
        notes->setFixedSize(0.0f, 96.0f);
        auto notes_col = field("Notes", notes);
        f->notes->setAccessibilityLabel(fbx::xkit::tr("Notes"));
        col->addChild(notes_col);

        f->minutes = {0, -1, 5, 10, 15, 30, 60, 120, 1440, 2880, 10080};     // (-1: at the time of the event)
        const int was = old.remind_at_start ? -1 : old.reminder;
        if (std::find(f->minutes.begin(), f->minutes.end(), was) == f->minutes.end())
            f->minutes.insert(std::lower_bound(f->minutes.begin() + 2, f->minutes.end(), was), was);
        std::vector<std::string> reminders;
        for (const int m : f->minutes) reminders.push_back(reminderText(m));
        f->reminder = std::make_shared<DropdownWidget>(reminders, static_cast<int>(std::find(f->minutes.begin(), f->minutes.end(), was) - f->minutes.begin()));
        auto reminder_row = row();
        reminder_row->addChild(field("Reminder", f->reminder));

        f->wrong = label("", textSize(TextRole::Body), ThemeRole::Danger);
        auto save = button(old.id ? "Update" : "Save", kBlue, [this] { saveForm(); });
        auto cancel = button("Cancel", ThemeRole::SurfaceRaised, [this] { rebuild(); });
        save->setPadding(8.0f);
        cancel->setPadding(8.0f);
        auto buttons = std::make_shared<FlexRow>(Widgets{save, cancel, f->wrong});
        buttons->setCrossAxisAlignment(CrossAxisAlignment::Center);
        buttons->setGap(12.0f);
        col->addChild(std::make_shared<Spacer>(0, 4));
        col->addChild(buttons);
        f->arrange();

        auto middle = std::make_shared<FlexRow>(Widgets{col});
        middle->setPadding(16.0f);
        auto scroll = std::make_shared<ScrollViewWidget>(middle);
        scroll->setFlexGrow(1.0f);
        content_->addChild(scroll);
        f->as_opened = f->filled();
    }

    void saveForm() {
        const auto f = form_;
        if (f->saving) return;
        const auto dayIn = [](const std::shared_ptr<DatePickerWidget>& p) { const Date d = p->value(); return dayOf(d.year, d.month, d.day); };
        Event e = f->old;
        e.title = f->title->text();
        e.place = f->place->text();
        e.notes = f->notes->text();
        e.day = dayIn(f->date);
        e.all_day = f->all_day->value();
        const int reminder = f->minutes[static_cast<size_t>(std::max(0, f->reminder->selected()))];
        e.reminder = std::max(reminder, 0);
        e.remind_at_start = reminder < 0;
        if (e.title.find_first_not_of(' ') == std::string::npos) return f->wrong->setText(fbx::xkit::tr("Enter a title."));
        if (e.all_day) e.start = e.end = 0;
        else if (!readClock(f->start->text(), e.start) || !readClock(f->end->text(), e.end)) return f->wrong->setText(fbx::xkit::tr("Enter the times like 09:30."));
        if (!f->only) {
            const int way = f->repeat->selected();
            if (way < 5) {                               // (the sixth is the rule it had)
                e.repeat = static_cast<Repeat>(way);
                e.every = 1;
                e.weekdays = 0;
                e.nth = 0;
            }
            if (e.repeat != f->old.repeat) e.skipped.clear();
            e.until = e.repeat != Repeat::Never && f->stop->selected() == 1 ? dayIn(f->until) : kNoDay;
            if (e.until != kNoDay && e.until < e.day) return f->wrong->setText(fbx::xkit::tr("The last day is before the first."));
        }
        f->saving = true;
        callWithText<CalendarSaved>(kService, e.id ? CalendarOpcode::UpdateEvent : CalendarOpcode::AddEvent, CalendarChange{e.id, f->only ? 1u : 0u, f->day, {}},
                                    personal::writeAll<Event>({e}), [this, f, day = e.day](const CalendarSaved& r, const std::string&) {
            f->saving = false;
            if (!r.ok_) return f->wrong->setText(fbx::xkit::tr(r.id_ ? "Couldn't be saved. Is the disk full?" : "This event was deleted meanwhile."));
            if (form_ != f || !writing_) return;
            day_ = day;
            rebuild();
            load();
        });
    }

    // ── Calendar files ──────────────────────────────────────────────────────
    static bool isIcs(const std::string& path) { return path.size() > 4 && ::strcasecmp(path.c_str() + path.size() - 4, ".ics") == 0; }
    // One opened in Files, say: its events are added once that's wanted.
    void offer(const std::string& path) {
        if (path.size() >= sizeof(CalendarImportRequest{}.path_)) return status_->setText(fbx::xkit::tr("Couldn't open that file."));
        Dialog::show(fbx::xkit::trf("Add the events in “{0}”?", {path.substr(path.rfind('/') + 1)}), fbx::xkit::tr("They're added to your calendar."),
                     {{fbx::xkit::tr("Add"), [this, path] { import({}, path); }}, {fbx::xkit::tr("Cancel"), nullptr}});
    }
    void pickToImport() {
        auto* bus = XApplication::getBus();
        if (!bus) return;
        XFileDialog::pickToOpen(*bus, fbx::xkit::tr("Import calendar"), "", [this](XFileDialog::Picked p) {
            if (p.fd) import(std::move(p.fd), p.path);
            else if (!p.cancelled) status_->setText(fbx::xkit::tr("Couldn't open that file."));
        });
    }

    // The service reads the one file it's handed (or, of one dragged from elsewhere, its path).
    void import(fbx::xserver::UniqueFd file, const std::string& path) {
        auto* bus = XApplication::getBus();
        if (!bus) return;
        CalendarImportRequest req{};
        std::strncpy(req.path_, path.c_str(), sizeof(req.path_) - 1);
        std::optional<fbx::xserver::UniqueFd> fd;
        if (file) fd = std::move(file);
        bus->Call(kService, static_cast<uint32_t>(CalendarOpcode::ImportIcs), {reinterpret_cast<const uint8_t*>(&req), sizeof(req)}, [this](const XBusMessage& m) {
            CalendarImportResult r{};
            std::memcpy(&r, m.payload_, sizeof(r));
            std::string s = r.imported_ ? fbx::xkit::trf(r.imported_ == 1 ? "Imported {0} event." : "Imported {0} events.", {std::to_string(r.imported_)}) : fbx::xkit::tr("No events found in that file.");
            if (r.simplified_) s += " " + fbx::xkit::trf("{0} of them last several days or repeat in a way Calendar can't: only the first day is here.", {std::to_string(r.simplified_)});
            status_->setText(s);
        }, std::move(fd));
    }

    void exportAll() {
        callWithText<CalendarSaved>(kService, CalendarOpcode::ExportIcs, 0u, "", [this](const CalendarSaved& r, const std::string& text) {
            auto* bus = XApplication::getBus();
            if (!bus || !r.ok_ || !r.id_) return status_->setText(fbx::xkit::tr("There are no events to export."));
            XFileDialog::pickToSave(*bus, fbx::xkit::tr("Export calendar"), "Calendar.ics", [this, text, n = r.id_](XFileDialog::Picked p) {
                if (p.cancelled) return;
                status_->setText(writeWhole(p.fd.get(), text) ? fbx::xkit::trf(n == 1 ? "Exported {0} event." : "Exported {0} events.", {std::to_string(n)}) : fbx::xkit::tr("Couldn't write that file."));
            });
        });
    }

    View view_ = View::Month;
    int  day_ = 0;                         // the one shown, or in the month or week shown
    int  drawn_ = 0;                       // today, when it was last drawn
    std::vector<OnDay> events_;
    bool writing_ = false;                 // the form is there: not to be replaced
    std::shared_ptr<Form> form_;
    std::shared_ptr<FlexColumn> content_;
    std::shared_ptr<TextWidget> title_, status_;
};

}  // namespace

int main(int argc, char** argv) {
    std::string open;                                   // --open <what>: from a notification or the search
    for (int i = 1; i + 1 < argc; ++i) if (std::strcmp(argv[i], "--open") == 0) open = argv[i + 1];
    static Calendar calendar;
    return XApplication::Run(calendar.build(), "/tmp/freebsdx.sock", /*sandboxed=*/false, /*is_shell=*/false,
                             [open](XBusClient& xbus) { calendar.start(xbus, open); });
}
