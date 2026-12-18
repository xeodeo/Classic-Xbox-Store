#include "store/DownloadQueue.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

using DownloadQueue::Effect;
using DownloadQueue::EntryId;
using DownloadQueue::Outcome;
using DownloadQueue::Queue;
using DownloadQueue::State;

static Catalog::Game game(const char* title)
{
    Catalog::Game g;
    g.file = std::string(title) + " (USA).zip";
    g.title = title;
    g.region = "USA";
    g.collection = "microsoft_xbox_h";
    g.size = 6000000000LL;
    return g;
}

static EntryId added(Queue& q, const char* title)
{
    const auto id = q.add(game(title), 'F');
    CHECK(id.has_value());
    return id.value_or(EntryId{0});
}

static std::string titles(const Queue& q)
{
    std::string out;
    for (const auto& e : q.entries()) out += e.game.title + (e.state == State::Active ? "*" : "") + " ";
    return out;
}

static bool hasState(const Queue& q, EntryId id, State state)
{
    const auto* e = q.find(id);
    return e && e->state == state;
}

static bool starts(Queue& q, EntryId expected)
{
    const auto id = q.startNext();
    return id && *id == expected;
}

static Queue parsed(const std::string& text)
{
    auto result = Queue::parse(text);
    CHECK(result.has_value());
    return result ? result->queue : Queue();
}

static void adds_entries_in_order_and_rejects_duplicates()
{
    Queue q;
    CHECK(q.add(game("Halo"), 'F'));
    CHECK(q.add(game("Jade Empire"), 'E'));
    CHECK(!q.add(game("Halo"), 'E'));
    CHECK(titles(q) == "Halo Jade Empire ");
    CHECK(q.entries()[0].drive == 'F');
}

static void starts_the_first_waiting_entry_one_at_a_time()
{
    Queue q;
    const EntryId a = added(q, "A");
    added(q, "B");
    CHECK(starts(q, a));
    CHECK(!q.startNext());
    CHECK(titles(q) == "A* B ");
}

static void finished_entries_leave_the_queue()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    q.startNext();
    CHECK(q.finish(a, Outcome::Done) == Effect::None);
    CHECK(titles(q) == "B ");
    CHECK(starts(q, b));
    q.finish(b, Outcome::Cancelled);
    CHECK(q.entries().empty());
}

static void failure_keeps_the_entry_with_its_reason()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    q.startNext();
    CHECK(q.fail(a, "connection lost") == Effect::None);
    CHECK(hasState(q, a, State::Failed));
    CHECK(q.find(a)->failure == std::optional<std::string>("connection lost"));
    CHECK(starts(q, b));   // the queue goes on
}

static void pausing_the_active_entry_stops_it_and_the_queue_goes_on()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    q.startNext();
    CHECK(q.pause(a) == Effect::PauseActive);
    CHECK(hasState(q, a, State::Pausing));
    CHECK(!q.resume(a));
    CHECK(!q.downloadNow(a));
    CHECK(!q.startNext());   // still running until the installer reports
    q.finish(a, Outcome::Paused);
    CHECK(hasState(q, a, State::Paused));
    CHECK(starts(q, b));
}

static void a_pausing_entry_can_still_finish_or_fail()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    q.startNext();
    q.pause(a);
    q.finish(a, Outcome::Done);   // it completed before it could stop
    CHECK(titles(q) == "B ");
    q.startNext();
    q.pause(b);
    q.fail(b, "disk full");
    CHECK(hasState(q, b, State::Failed));
}

static void pausing_a_waiting_entry_skips_it()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    CHECK(q.pause(a) == Effect::None);
    CHECK(hasState(q, a, State::Paused));
    CHECK(starts(q, b));
}

static void resume_puts_the_entry_back_in_line()
{
    Queue q;
    const EntryId a = added(q, "A");
    added(q, "B");
    q.pause(a);
    CHECK(q.resume(a));
    CHECK(hasState(q, a, State::Waiting));
    CHECK(starts(q, a));
    CHECK(!q.resume(a));   // active: nothing to resume
}

static void resume_retries_a_failed_entry()
{
    Queue q;
    const EntryId a = added(q, "A");
    q.startNext();
    q.fail(a, "x");
    CHECK(q.resume(a));
    CHECK(!q.find(a)->failure);
    CHECK(starts(q, a));
}

static void download_now_moves_the_entry_behind_the_running_one()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    const EntryId c = added(q, "C");
    q.startNext();
    CHECK(q.downloadNow(c));
    CHECK(titles(q) == "A* C B ");
    q.pause(a);   // pausing: still running
    CHECK(q.downloadNow(b));
    CHECK(titles(q) == "A B C ");
}

static void download_now_wakes_a_paused_or_failed_entry()
{
    Queue q;
    added(q, "A");
    const EntryId b = added(q, "B");
    q.pause(b);
    CHECK(q.downloadNow(b));
    CHECK(hasState(q, b, State::Waiting));
    CHECK(starts(q, b));
    q.fail(b, "x");
    CHECK(q.downloadNow(b));
    CHECK(!q.find(b)->failure);
    CHECK(starts(q, b));
}

static void remove_tells_what_to_clean_up()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    const EntryId c = added(q, "C");
    q.startNext();
    q.pause(c);
    CHECK(q.remove(a) == Effect::CancelActive);
    CHECK(q.remove(c) == Effect::DeleteData);
    CHECK(q.remove(b) == Effect::DeleteData);   // a waiting entry may hold data from an earlier pause
    CHECK(q.entries().empty());
    CHECK(q.remove(a) == Effect::None);
}

static void removing_a_pausing_entry_cancels_it()
{
    Queue q;
    const EntryId a = added(q, "A");
    q.startNext();
    q.pause(a);
    CHECK(q.remove(a) == Effect::CancelActive);
}

static void late_reports_for_removed_entries_delete_kept_data()
{
    Queue q;
    const EntryId a = added(q, "A");
    q.startNext();
    q.remove(a);   // the installer had already stopped: cancel comes too late
    CHECK(q.finish(a, Outcome::Paused) == Effect::DeleteData);
    CHECK(q.fail(a, "x") == Effect::DeleteData);
    CHECK(q.finish(a, Outcome::Cancelled) == Effect::None);
    CHECK(q.finish(a, Outcome::Done) == Effect::None);
    CHECK(q.entries().empty());
}

static void saves_and_restores_the_queue()
{
    Queue q;
    const EntryId halo = added(q, "Halo");
    const auto jade = q.add(game("Jade Empire"), 'E');
    q.add(game("Fable"), 'G');
    q.startNext();
    q.pause(jade.value_or(EntryId{0}));
    added(q, "Ninja\tGaiden\r\n");
    const std::string text = q.format();
    CHECK(text == "cxs-queue 1\r\n"
                  "1\twaiting\tF\t6000000000\tmicrosoft_xbox_h\tHalo (USA).zip\tHalo\tUSA\t\r\n"
                  "2\tpaused\tE\t6000000000\tmicrosoft_xbox_h\tJade Empire (USA).zip\tJade Empire\tUSA\t\r\n"
                  "3\twaiting\tG\t6000000000\tmicrosoft_xbox_h\tFable (USA).zip\tFable\tUSA\t\r\n"
                  "4\twaiting\tF\t6000000000\tmicrosoft_xbox_h\tNinja Gaiden   (USA).zip\tNinja Gaiden  \tUSA\t\r\n");
    const auto restored = Queue::parse(text);
    CHECK(restored && restored->droppedLines == 0);
    Queue r = parsed(text);
    CHECK(r.format() == text);
    CHECK(starts(r, halo));   // the running one continues first
    const auto next = r.add(game("Next"), 'F');
    CHECK(next && next->value == 5);
}

static void the_running_entry_is_saved_first()
{
    Queue q;
    const EntryId a = added(q, "A");
    const EntryId b = added(q, "B");
    added(q, "C");
    q.pause(a);
    q.startNext();   // B
    q.resume(a);     // A is back in line, ahead of B
    Queue r = parsed(q.format());
    CHECK(titles(r) == "B A C ");
    CHECK(starts(r, b));
}

static void a_pausing_entry_is_saved_paused()
{
    Queue q;
    const EntryId a = added(q, "A");
    q.startNext();
    q.pause(a);
    Queue r = parsed(q.format());
    CHECK(hasState(r, a, State::Paused));
    CHECK(!r.startNext());
}

static void restores_failure_reasons()
{
    Queue q;
    const EntryId a = added(q, "A");
    q.startNext();
    q.fail(a, "no space on F:");
    Queue r = parsed(q.format());
    CHECK(hasState(r, a, State::Failed));
    CHECK(r.find(a) && r.find(a)->failure == std::optional<std::string>("no space on F:"));
}

static void accepts_unix_line_endings()
{
    Queue r = parsed("cxs-queue 1\n1\twaiting\tF\t1\tc\tA.zip\tA\tUSA\t\n");
    CHECK(titles(r) == "A ");
}

static void counts_damaged_lines()
{
    const auto result = Queue::parse("cxs-queue 1\r\n"
                                     "1\twaiting\tF\tbig\tc\tA.zip\tA\tUSA\t\r\n"
                                     "2\tsleeping\tF\t1\tc\tB.zip\tB\tUSA\t\r\n"
                                     "3\twaiting\tF\t1\tc\tC.zip\n"
                                     "4\twaiting\tf\t1\tc\tD.zip\tD\tUSA\t\r\n"
                                     "5\twaiting\tF\t-5\tc\tE.zip\tE\tUSA\t\r\n"
                                     "0\twaiting\tF\t1\tc\tF.zip\tF\tUSA\t\r\n"
                                     "4294967295\twaiting\tF\t1\tc\tG.zip\tG\tUSA\t\r\n"
                                     "7\twaiting\tF\t1\tc\tH.zip\tH\tUSA\t\r\n"
                                     "7\twaiting\tF\t1\tc\tI.zip\tI\tUSA\t\r\n"
                                     "8\twaiting\tF\t1\tc\tH.zip\tH2\tUSA\t\r\n");
    CHECK(result && result->droppedLines == 9);
    CHECK(result && titles(result->queue) == "H ");
}

static void rejects_an_unknown_format()
{
    CHECK(!Queue::parse("cxs-queue 2\r\n1\twaiting\tF\t1\tc\tA.zip\tA\tUSA\t\r\n"));
    CHECK(!Queue::parse(""));
}

static void counts_the_work_left()
{
    Queue q;
    CHECK(q.pending().games == 0 && q.pending().waitingZipBytes == 0);
    const EntryId a = added(q, "A");
    added(q, "B");
    const EntryId c = added(q, "C");
    q.startNext();
    q.pause(c);
    // The running entry and B count as games; only B's ZIP is still waiting.
    CHECK(q.pending().games == 2);
    CHECK(q.pending().waitingZipBytes == 6000000000LL);
    q.finish(a, Outcome::Done);
    CHECK(q.pending().games == 1);
}

static void offers_the_actions_of_each_state()
{
    using DownloadQueue::Action;
    using DownloadQueue::State;
    CHECK(DownloadQueue::actions(State::Active) == (std::vector<Action>{Action::Pause, Action::Remove}));
    CHECK(DownloadQueue::actions(State::Waiting) ==
          (std::vector<Action>{Action::Pause, Action::DownloadNow, Action::Remove}));
    CHECK(DownloadQueue::actions(State::Paused) ==
          (std::vector<Action>{Action::Resume, Action::DownloadNow, Action::Remove}));
    CHECK(DownloadQueue::actions(State::Failed) ==
          (std::vector<Action>{Action::Resume, Action::DownloadNow, Action::Remove}));
    CHECK(DownloadQueue::actions(State::Pausing) == (std::vector<Action>{Action::Remove}));
}

int main()
{
    offers_the_actions_of_each_state();
    adds_entries_in_order_and_rejects_duplicates();
    counts_the_work_left();
    starts_the_first_waiting_entry_one_at_a_time();
    finished_entries_leave_the_queue();
    failure_keeps_the_entry_with_its_reason();
    pausing_the_active_entry_stops_it_and_the_queue_goes_on();
    a_pausing_entry_can_still_finish_or_fail();
    pausing_a_waiting_entry_skips_it();
    resume_puts_the_entry_back_in_line();
    resume_retries_a_failed_entry();
    download_now_moves_the_entry_behind_the_running_one();
    download_now_wakes_a_paused_or_failed_entry();
    remove_tells_what_to_clean_up();
    removing_a_pausing_entry_cancels_it();
    late_reports_for_removed_entries_delete_kept_data();
    saves_and_restores_the_queue();
    the_running_entry_is_saved_first();
    a_pausing_entry_is_saved_paused();
    restores_failure_reasons();
    accepts_unix_line_endings();
    counts_damaged_lines();
    rejects_an_unknown_format();
    if (failures) fprintf(stderr, "test_download_queue: %d failures\n", failures);
    else printf("test_download_queue: ok\n");
    return failures ? 1 : 0;
}
