// University Course Enrollment System - Discrete-Event Simulation
// Data Structures & Algorithms - Project 7
//
// Build : g++ -std=c++11 -O2 -Wall -Wextra -o enroll main.cpp
// Run   : ./enroll input.txt output.txt              (silent mode)
//         ./enroll < input.txt                       (stdin/stdout, for online compilers)
//         ./enroll input.txt output.txt --interactive [--students]
//
// Data structures used
//   Events            : std::deque (FIFO queue, sorted by timestep, stable)
//   Prerequisites     : directed graph (adjacency lists: course -> its prerequisites)
//   Section roster    : std::unordered_set<SID>           O(1)
//   Section waitlist  : std::set<WaitEntry> (ordered priority queue that also
//                       allows O(log n) removal + in-order scan to skip
//                       candidates that became ineligible)
//   Student schedule  : std::map<start,(end,SecID)> (balanced tree) O(log k) overlap check
//   Completed courses : std::unordered_set<CID>           O(1)
//   Output log        : std::vector<std::string>

#include <algorithm>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace std;

// ----------------------------------------------------------------------------
// Basic building blocks
// ----------------------------------------------------------------------------
struct Interval {
    int s, e;  // half-open [s, e): back-to-back classes do not conflict
    Interval(int s_ = 0, int e_ = 0) : s(s_), e(e_) {}
};

// std::make_unique only exists from C++14; this keeps the code C++11-compatible.
template <typename T, typename... Args>
unique_ptr<T> makeUnique(Args&&... args) {
    return unique_ptr<T>(new T(std::forward<Args>(args)...));
}

static int levelRank(const string& name) {
    if (name == "Senior") return 4;
    if (name == "Junior") return 3;
    if (name == "Sophomore") return 2;
    return 1;  // Freshman (default)
}

class Course {
public:
    string id;
    int credits = 3;            // default if not specified in the input
    vector<string> prereqs;     // incoming edges of the prerequisite graph
};

// WaitlistKey = (LevelRank desc, RequestTS asc, GPA desc); seq makes it stable.
struct WaitEntry {
    int level = 1;
    int reqTS = 0;
    double gpa = 0;
    long seq = 0;
    string sid;
    bool operator<(const WaitEntry& o) const {
        if (level != o.level) return level > o.level;
        if (reqTS != o.reqTS) return reqTS < o.reqTS;
        if (gpa != o.gpa) return gpa > o.gpa;
        return seq < o.seq;
    }
};

class Section {
public:
    string id, cid;
    int capacity = 0;
    Interval slot;
    bool open = true;
    unordered_set<string> roster;
    set<WaitEntry> waitlist;
    unordered_map<string, WaitEntry> waitIdx;  // sid -> entry (for O(1) lookup)
};

class Student {
public:
    string id, levelName;
    int level = 1;
    double gpa = 0;
    int maxCredits = 0;
    int credits = 0;
    unordered_set<string> completed;                // completed CIDs
    unordered_set<string> courses;                  // CIDs currently enrolled in
    map<int, pair<int, string>> schedule;           // start -> (end, SecID)

    bool hasConflict(const Interval& iv) const {
        auto it = schedule.lower_bound(iv.s);
        if (it != schedule.end() && it->first < iv.e) return true;
        if (it != schedule.begin()) {
            auto p = prev(it);
            if (p->second.first > iv.s) return true;
        }
        return false;
    }
    void add(const Section& sec, int cr) {
        schedule[sec.slot.s] = {sec.slot.e, sec.id};
        courses.insert(sec.cid);
        credits += cr;
    }
    void remove(const Section& sec, int cr) {
        schedule.erase(sec.slot.s);
        courses.erase(sec.cid);
        credits -= cr;
    }
};

// ----------------------------------------------------------------------------
// Events (abstract base + derived)
// ----------------------------------------------------------------------------
class Simulator;

class Event {
public:
    int ts = 0;
    explicit Event(int t) : ts(t) {}
    virtual ~Event() = default;
    virtual void execute(Simulator& sim) = 0;
    virtual string describe() const = 0;
};

// ----------------------------------------------------------------------------
// Simulator
// ----------------------------------------------------------------------------
struct LevelStats {
    int requests = 0, ok = 0, promoted = 0;
};

class Simulator {
public:
    // ---- world state ----
    unordered_map<string, Course> courses;
    unordered_map<string, Section> sections;
    vector<string> sectionOrder;
    unordered_map<string, Student> students;
    vector<string> studentOrder;
    deque<unique_ptr<Event>> events;
    vector<string> logLines;
    long waitSeq = 0;

    // ---- statistics ----
    int reqTotal = 0, reqOk = 0, reqWait = 0, reqRej = 0;
    int promotions = 0;
    long latencySum = 0;
    int cTime = 0, cPrereq = 0, cCredits = 0;
    map<string, LevelStats> byLevel;  // keyed by level name
    vector<string> promotedThisStep;

    // ---- I/O ----
    bool load(istream& in);
    void run(bool interactive, bool showStudents);
    bool writeOutput(const string& path) const;
    void writeAll(ostream& os) const;

    // ---- event handlers ----
    void onEnroll(int ts, const string& sid, const string& secId);
    void onDrop(int ts, const string& sid, const string& secId);
    void onOpen(int ts, const string& secId, const string& cid, int cap, Interval slot);
    void onClose(int ts, const string& secId);
    void onSwap(int ts, const string& sid, const string& from, const string& to);

private:
    Course& course(const string& cid) {
        auto it = courses.find(cid);
        if (it == courses.end()) {
            it = courses.emplace(cid, Course()).first;
            it->second.id = cid;
        }
        return it->second;
    }
    void addSection(const string& id, const string& cid, int cap, Interval slot) {
        Section s;
        s.id = id;
        s.cid = cid;
        s.capacity = cap;
        s.slot = slot;
        course(cid);
        if (!sections.count(id)) sectionOrder.push_back(id);
        sections[id] = std::move(s);
    }
    void log(int ts, const string& action, const string& sid, const string& sec,
             const string& result, const string& reason = "") {
        ostringstream o;
        o << ts << " " << action << " " << sid << " " << sec << " " << result;
        if (!reason.empty()) o << " " << reason;
        logLines.push_back(o.str());
    }
    string check(const Student& st, const Section& sec);
    void countConflict(const string& reason) {
        if (reason == "Conflict") ++cTime;
        else if (reason == "Prereq") ++cPrereq;
        else if (reason == "Credits") ++cCredits;
    }
    void promote(const string& secId, int ts);
    void snapshot(int ts, size_t logStart, bool showStudents) const;
    void writeSummary(ostream& os) const;
};

// Validation order: duplicate -> 1) prerequisites -> 2) time conflict -> 3) credits.
// (Seat capacity, step 4, is decided by the caller.)
string Simulator::check(const Student& st, const Section& sec) {
    if (st.courses.count(sec.cid)) return "Duplicate";
    for (const string& p : course(sec.cid).prereqs)
        if (!st.completed.count(p)) return "Prereq";
    if (st.hasConflict(sec.slot)) return "Conflict";
    if (st.credits + course(sec.cid).credits > st.maxCredits) return "Credits";
    return "";
}

// Promote the highest-priority *eligible* waitlisted students while seats exist.
// Candidates that now conflict (time/credits/duplicate) are skipped, not removed.
void Simulator::promote(const string& secId, int ts) {
    Section& sec = sections[secId];
    if (!sec.open) return;
    while ((int)sec.roster.size() < sec.capacity) {
        bool found = false;
        for (auto it = sec.waitlist.begin(); it != sec.waitlist.end(); ++it) {
            Student& st = students[it->sid];
            if (!check(st, sec).empty()) continue;
            string sid = it->sid;
            int reqTS = it->reqTS;
            sec.waitIdx.erase(sid);
            sec.waitlist.erase(it);
            sec.roster.insert(sid);
            st.add(sec, course(sec.cid).credits);
            ++promotions;
            latencySum += (ts - reqTS);
            ++byLevel[st.levelName].promoted;
            log(ts, "Promote", sid, secId, "OK");
            promotedThisStep.push_back(sid + " -> " + secId);
            found = true;
            break;
        }
        if (!found) break;
    }
}

void Simulator::onEnroll(int ts, const string& sid, const string& secId) {
    ++reqTotal;
    auto sit = students.find(sid);
    if (sit == students.end()) {
        ++reqRej;
        log(ts, "Enroll", sid, secId, "Rejected", "NoSuchStudent");
        return;
    }
    Student& st = sit->second;
    ++byLevel[st.levelName].requests;

    auto sc = sections.find(secId);
    if (sc == sections.end()) {
        ++reqRej;
        log(ts, "Enroll", sid, secId, "Rejected", "NoSuchSection");
        return;
    }
    Section& sec = sc->second;
    if (!sec.open) {
        ++reqRej;
        log(ts, "Enroll", sid, secId, "Rejected", "Closed");
        return;
    }
    if (sec.roster.count(sid) || sec.waitIdx.count(sid)) {
        ++reqRej;
        log(ts, "Enroll", sid, secId, "Rejected", "Duplicate");
        return;
    }
    string reason = check(st, sec);
    if (!reason.empty()) {
        ++reqRej;
        countConflict(reason);
        log(ts, "Enroll", sid, secId, "Rejected", reason);
        return;
    }
    if ((int)sec.roster.size() >= sec.capacity) {
        ++reqWait;
        WaitEntry w;
        w.level = st.level;
        w.reqTS = ts;
        w.gpa = st.gpa;
        w.seq = waitSeq++;
        w.sid = sid;
        sec.waitlist.insert(w);
        sec.waitIdx[sid] = w;
        log(ts, "Enroll", sid, secId, "Waitlisted");
        return;
    }
    ++reqOk;
    ++byLevel[st.levelName].ok;
    sec.roster.insert(sid);
    st.add(sec, course(sec.cid).credits);
    log(ts, "Enroll", sid, secId, "OK");
}

void Simulator::onDrop(int ts, const string& sid, const string& secId) {
    auto sit = students.find(sid);
    auto sc = sections.find(secId);
    if (sit == students.end() || sc == sections.end()) {
        log(ts, "Drop", sid, secId, "Rejected",
            sit == students.end() ? "NoSuchStudent" : "NoSuchSection");
        return;
    }
    Student& st = sit->second;
    Section& sec = sc->second;
    if (sec.roster.count(sid)) {
        sec.roster.erase(sid);
        st.remove(sec, course(sec.cid).credits);
        log(ts, "Drop", sid, secId, "OK");
        promote(secId, ts);  // auto-promotion at the same TS
    } else if (sec.waitIdx.count(sid)) {
        sec.waitlist.erase(sec.waitIdx[sid]);
        sec.waitIdx.erase(sid);
        log(ts, "Drop", sid, secId, "OK", "RemovedFromWaitlist");
    } else {
        log(ts, "Drop", sid, secId, "Rejected", "NotEnrolled");
    }
}

void Simulator::onOpen(int ts, const string& secId, const string& cid, int cap, Interval slot) {
    auto it = sections.find(secId);
    if (it != sections.end() && it->second.open) {
        log(ts, "Open", "-", secId, "Rejected", "AlreadyOpen");
        return;
    }
    addSection(secId, cid, cap, slot);  // new section or re-activation of a closed one
    log(ts, "Open", "-", secId, "OK");
    promote(secId, ts);
}

void Simulator::onClose(int ts, const string& secId) {
    auto it = sections.find(secId);
    if (it == sections.end()) {
        log(ts, "Close", "-", secId, "Rejected", "NoSuchSection");
        return;
    }
    Section& sec = it->second;
    if (!sec.open) {
        log(ts, "Close", "-", secId, "Rejected", "AlreadyClosed");
        return;
    }
    log(ts, "Close", "-", secId, "OK");
    vector<string> enrolled(sec.roster.begin(), sec.roster.end());
    sort(enrolled.begin(), enrolled.end());
    for (const string& sid : enrolled) {
        students[sid].remove(sec, course(sec.cid).credits);
        log(ts, "Close", sid, secId, "OK", "Dropped");
    }
    sec.roster.clear();
    for (const WaitEntry& w : sec.waitlist) log(ts, "Close", w.sid, secId, "OK", "WaitlistRemoved");
    sec.waitlist.clear();
    sec.waitIdx.clear();
    sec.open = false;
}

// Atomic swap: release 'from' tentatively, validate 'to'; commit both or roll back.
void Simulator::onSwap(int ts, const string& sid, const string& from, const string& to) {
    string label = from + "->" + to;
    auto sit = students.find(sid);
    auto f = sections.find(from);
    auto t = sections.find(to);
    if (sit == students.end()) { log(ts, "Swap", sid, label, "Rejected", "NoSuchStudent"); return; }
    if (f == sections.end() || !f->second.roster.count(sid)) {
        log(ts, "Swap", sid, label, "Rejected", "NotEnrolled");
        return;
    }
    if (t == sections.end()) { log(ts, "Swap", sid, label, "Rejected", "NoSuchSection"); return; }
    if (!t->second.open) { log(ts, "Swap", sid, label, "Rejected", "Closed"); return; }
    if (from == to) { log(ts, "Swap", sid, label, "Rejected", "SameSection"); return; }

    Student& st = sit->second;
    Section& F = f->second;
    Section& T = t->second;
    if (T.roster.count(sid) || T.waitIdx.count(sid)) {
        log(ts, "Swap", sid, label, "Rejected", "Duplicate");
        return;
    }

    st.remove(F, course(F.cid).credits);  // tentative release
    string reason = check(st, T);
    if (reason.empty() && (int)T.roster.size() >= T.capacity) reason = "Full";
    if (!reason.empty()) {
        st.add(F, course(F.cid).credits);  // rollback: schedule unchanged
        countConflict(reason);
        log(ts, "Swap", sid, label, "Rejected", reason);
        return;
    }
    F.roster.erase(sid);
    T.roster.insert(sid);
    st.add(T, course(T.cid).credits);
    log(ts, "Swap", sid, label, "OK");
    promote(from, ts);  // the released seat can be given to someone on the waitlist
}

// ----------------------------------------------------------------------------
// Concrete events
// ----------------------------------------------------------------------------
class EnrollEvent : public Event {
    string sid, sec;
public:
    EnrollEvent(int t, string s, string c) : Event(t), sid(move(s)), sec(move(c)) {}
    void execute(Simulator& sim) override { sim.onEnroll(ts, sid, sec); }
    string describe() const override { return "E " + to_string(ts) + " " + sid + " " + sec; }
};
class DropEvent : public Event {
    string sid, sec;
public:
    DropEvent(int t, string s, string c) : Event(t), sid(move(s)), sec(move(c)) {}
    void execute(Simulator& sim) override { sim.onDrop(ts, sid, sec); }
    string describe() const override { return "D " + to_string(ts) + " " + sid + " " + sec; }
};
class OpenEvent : public Event {
    string sec, cid;
    int cap;
    Interval slot;
public:
    OpenEvent(int t, string s, string c, int k, Interval iv)
        : Event(t), sec(move(s)), cid(move(c)), cap(k), slot(iv) {}
    void execute(Simulator& sim) override { sim.onOpen(ts, sec, cid, cap, slot); }
    string describe() const override {
        return "O " + to_string(ts) + " " + sec + " " + cid + " " + to_string(cap);
    }
};
class CloseEvent : public Event {
    string sec;
public:
    CloseEvent(int t, string s) : Event(t), sec(move(s)) {}
    void execute(Simulator& sim) override { sim.onClose(ts, sec); }
    string describe() const override { return "X " + to_string(ts) + " " + sec; }
};
class SwapEvent : public Event {
    string sid, from, to;
public:
    SwapEvent(int t, string s, string f, string o)
        : Event(t), sid(move(s)), from(move(f)), to(move(o)) {}
    void execute(Simulator& sim) override { sim.onSwap(ts, sid, from, to); }
    string describe() const override {
        return "S " + to_string(ts) + " " + sid + " " + from + " " + to;
    }
};

// ----------------------------------------------------------------------------
// Input
// Format (credits block is an optional extension; default is 3 credits/course):
//   C S P
//   P lines:  u v                    (u is a prerequisite of v)
//   [CREDITS n  then n pairs: CID credits]
//   CS
//   CS lines: SecID CID Capacity Start End
//   S lines:  SID Level GPA MaxCredits K c1..cK
//   M
//   M events
// ----------------------------------------------------------------------------
bool Simulator::load(istream& in) {
    int C, S, P;
    if (!(in >> C >> S >> P)) return false;

    for (int i = 0; i < P; ++i) {
        string u, v;
        in >> u >> v;
        course(u);
        course(v).prereqs.push_back(u);
    }

    string tok;
    in >> tok;
    if (tok == "CREDITS") {
        int n;
        in >> n;
        for (int i = 0; i < n; ++i) {
            string cid;
            int cr;
            in >> cid >> cr;
            course(cid).credits = cr;
        }
        in >> tok;
    }
    int CS = stoi(tok);
    for (int i = 0; i < CS; ++i) {
        string id, cid;
        int cap, s, e;
        in >> id >> cid >> cap >> s >> e;
        addSection(id, cid, cap, {s, e});
    }

    for (int i = 0; i < S; ++i) {
        Student st;
        int k;
        in >> st.id >> st.levelName >> st.gpa >> st.maxCredits >> k;
        st.level = levelRank(st.levelName);
        for (int j = 0; j < k; ++j) {
            string c;
            in >> c;
            st.completed.insert(c);
            course(c);
        }
        studentOrder.push_back(st.id);
        byLevel[st.levelName];  // make sure the level appears in the report
        students[st.id] = std::move(st);
    }

    int M;
    in >> M;
    vector<unique_ptr<Event>> tmp;
    for (int i = 0; i < M; ++i) {
        string code;
        int ts;
        in >> code >> ts;
        if (code == "E") {
            string sid, sec;
            in >> sid >> sec;
            tmp.push_back(makeUnique<EnrollEvent>(ts, sid, sec));
        } else if (code == "D") {
            string sid, sec;
            in >> sid >> sec;
            tmp.push_back(makeUnique<DropEvent>(ts, sid, sec));
        } else if (code == "O") {
            string sec, cid;
            int cap, s, e;
            in >> sec >> cid >> cap >> s >> e;
            tmp.push_back(makeUnique<OpenEvent>(ts, sec, cid, cap, Interval{s, e}));
        } else if (code == "X") {
            string sec;
            in >> sec;
            tmp.push_back(makeUnique<CloseEvent>(ts, sec));
        } else if (code == "S") {
            string sid, from, to;
            in >> sid >> from >> to;
            tmp.push_back(makeUnique<SwapEvent>(ts, sid, from, to));
        } else {
            cerr << "Unknown event code: " << code << "\n";
            return false;
        }
    }
    // chronological order; stable keeps input order for events in the same TS
    stable_sort(tmp.begin(), tmp.end(),
                [](const unique_ptr<Event>& a, const unique_ptr<Event>& b) { return a->ts < b->ts; });
    for (auto& e : tmp) events.push_back(std::move(e));
    return true;
}

// ----------------------------------------------------------------------------
// Main loop
// ----------------------------------------------------------------------------
void Simulator::snapshot(int ts, size_t logStart, bool showStudents) const {
    cout << "\n==================== Timestep " << ts << " ====================\n";
    cout << "Actions executed:\n";
    for (size_t i = logStart; i < logLines.size(); ++i) cout << "  " << logLines[i] << "\n";
    cout << "Promotions this step: ";
    if (promotedThisStep.empty()) cout << "none";
    for (const string& p : promotedThisStep) cout << "[" << p << "] ";
    cout << "\nUpcoming events: ";
    if (events.empty()) cout << "none";
    for (size_t i = 0; i < events.size() && i < 5; ++i) cout << "{" << events[i]->describe() << "} ";
    cout << "\nSections:\n";
    for (const string& id : sectionOrder) {
        const Section& s = sections.at(id);
        cout << "  " << id << " (" << s.cid << ") " << s.roster.size() << "/" << s.capacity
             << (s.open ? "" : " CLOSED") << "  waitlist=" << s.waitlist.size();
        if (!s.waitlist.empty()) cout << " head=" << s.waitlist.begin()->sid;
        cout << "\n";
    }
    if (showStudents) {
        cout << "Students:\n";
        for (const string& id : studentOrder) {
            const Student& st = students.at(id);
            cout << "  " << id << " [" << st.levelName << "] credits=" << st.credits << "/"
                 << st.maxCredits << " schedule:";
            if (st.schedule.empty()) cout << " (empty)";
            for (auto& kv : st.schedule)
                cout << " " << kv.second.second << "[" << kv.first << "-" << kv.second.first << "]";
            cout << "\n";
        }
    }
}

void Simulator::run(bool interactive, bool showStudents) {
    // The clock starts at 1 and jumps to the next timestep that has events;
    // waitlist cascades are handled immediately inside each timestep, so when
    // the queue is empty there is nothing pending.
    while (!events.empty()) {
        int ts = events.front()->ts;
        size_t logStart = logLines.size();
        promotedThisStep.clear();
        while (!events.empty() && events.front()->ts == ts) {
            unique_ptr<Event> e = std::move(events.front());
            events.pop_front();
            e->execute(*this);
        }
        if (interactive) {
            snapshot(ts, logStart, showStudents);
            if (!events.empty()) {
                cout << "\nPress Enter to advance... " << flush;
                cin.get();
            }
        }
    }
    if (interactive) cout << "\nSimulation finished.\n";
}

// ----------------------------------------------------------------------------
// Output
// ----------------------------------------------------------------------------
void Simulator::writeSummary(ostream& os) const {
    os << fixed << setprecision(2);
    os << "\n===== SUMMARY =====\n";
    os << "Request Outcomes:\n";
    os << "  Total enroll requests : " << reqTotal << "\n";
    os << "  Accepted (OK)         : " << reqOk << "\n";
    os << "  Waitlisted            : " << reqWait << "\n";
    os << "  Rejected              : " << reqRej << "\n";

    os << "Waitlist Latency & Churn:\n";
    if (promotions > 0)
        os << "  Average time-to-enroll: " << (double)latencySum / promotions << " timesteps\n";
    else
        os << "  Average time-to-enroll: N/A\n";
    os << "  Total promotions      : " << promotions << "\n";

    os << "Section Utilization:\n";
    for (const string& id : sectionOrder) {
        const Section& s = sections.at(id);
        double u = s.capacity > 0 ? 100.0 * s.roster.size() / s.capacity : 0.0;
        os << "  " << id << " (" << s.cid << "): " << s.roster.size() << "/" << s.capacity << " = "
           << u << "%" << (s.open ? "" : " [CLOSED]") << "\n";
    }

    os << "Fairness (acceptance rate by student level):\n";
    const char* order[] = {"Senior", "Junior", "Sophomore", "Freshman"};
    for (const char* name : order) {
        auto it = byLevel.find(name);
        if (it == byLevel.end()) continue;
        const LevelStats& l = it->second;
        double direct = l.requests ? 100.0 * l.ok / l.requests : 0.0;
        double eventual = l.requests ? 100.0 * (l.ok + l.promoted) / l.requests : 0.0;
        os << "  " << setw(9) << left << name << right << ": " << l.ok << "/" << l.requests
           << " accepted directly = " << direct << "%, incl. promotions = " << eventual << "%\n";
    }
    os << "Conflicts Prevented:\n";
    os << "  Time     : " << cTime << "\n";
    os << "  Prereq   : " << cPrereq << "\n";
    os << "  Credits  : " << cCredits << "\n";
}

void Simulator::writeAll(ostream& os) const {
    for (const string& l : logLines) os << l << "\n";
    writeSummary(os);
}

bool Simulator::writeOutput(const string& path) const {
    ofstream out(path);
    if (!out) return false;
    writeAll(out);
    return true;
}

// ----------------------------------------------------------------------------
// Online-compiler mode: when the program is started with NO arguments and
// USE_EMBEDDED_INPUT is true, the input below is used (no pasting needed).
// Edit the text between R"( and )" to test other scenarios.
// Set USE_EMBEDDED_INPUT to false to read the input from stdin instead.
// ----------------------------------------------------------------------------
static const bool USE_EMBEDDED_INPUT = true;
static const char* EMBEDDED_INPUT = R"(
3 3 2
CS101 CS201
CS201 CS301
3
SEC1 CS201 1 100 115
SEC2 CS201 2 200 215
SEC3 CS301 2 100 115
S101 Senior 3.8 18 2 CS101 CS201
S102 Junior 3.5 15 1 CS101
S103 Freshman 3.9 15 1 CS101
5
E 1 S103 SEC1
E 2 S102 SEC1
E 3 S101 SEC3
D 5 S103 SEC1
S 6 S101 SEC3 SEC2
)";

int main(int argc, char** argv) {
    // No arguments -> online-compiler mode: read the input from stdin and
    // print the log + summary to stdout (paste the input in the console).
    if (argc < 2) {
        Simulator sim;
        istringstream embedded(EMBEDDED_INPUT);
        istream& src = USE_EMBEDDED_INPUT ? static_cast<istream&>(embedded) : static_cast<istream&>(cin);
        if (!sim.load(src)) {
            cerr << "Failed to parse the input\n";
            return 1;
        }
        sim.run(false, false);
        sim.writeAll(cout);
        return 0;
    }

    string inPath = argv[1];
    string outPath = "output.txt";
    bool interactive = false, showStudents = false;
    for (int i = 2; i < argc; ++i) {
        string a = argv[i];
        if (a == "--interactive" || a == "-i") interactive = true;
        else if (a == "--students") showStudents = true;
        else outPath = a;
    }

    ifstream in(inPath);
    Simulator sim;
    if (!in || !sim.load(in)) {
        cerr << "Failed to read/parse input file: " << inPath << "\n";
        return 1;
    }
    sim.run(interactive, showStudents);
    if (!sim.writeOutput(outPath)) {
        cerr << "Failed to write output file: " << outPath << "\n";
        return 1;
    }
    if (interactive) cout << "Output written to " << outPath << "\n";
    return 0;
}