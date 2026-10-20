#pragma once
#include "resp.hpp"
#include <chrono>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <set>
#include <system_error>
#include <unordered_map>
#include <sys/file.h>
#include <unistd.h>

inline void systemError(const char* action)
{
    throw std::system_error(errno, std::generic_category(), action);
}

class Store
{
    struct Entry
    {
        string value;
        long long deadline = 0;
    };
    std::unordered_map<string, Entry> items;
    std::set<std::pair<long long, string>> deadlines;
    int log = -1;

    static long long now()
    {
        using namespace std::chrono;
        return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    }

    void erase(const string& key)
    {
        auto it = items.find(key);
        if (it == items.end()) return;
        if (it->second.deadline) deadlines.erase({it->second.deadline, key});
        items.erase(it);
    }

    void apply(const Args& a)
    {
        if (a[0] == "SET" && a.size() == 3)
        {
            erase(a[1]);
            items[a[1]].value = a[2];
        }
        else if (a[0] == "DEL" && a.size() >= 2)
        {
            for (size_t i = 1; i < a.size(); ++i) erase(a[i]);
        }
        else if (a[0] == "PEXPIREAT" && a.size() == 3)
        {
            long long t;
            if (!number(a[2], t) || t <= 0) throw BadFrame();
            auto it = items.find(a[1]);
            if (it == items.end()) return;
            if (it->second.deadline) deadlines.erase({it->second.deadline, a[1]});
            it->second.deadline = t;
            deadlines.emplace(t, a[1]);
        }
        else throw BadFrame();
    }

    void commit(const Args& a)
    {
        if (log >= 0)
        {
            string bytes = encode(a);
            size_t pos = 0;
            while (pos < bytes.size())
            {
                auto written = write(log, bytes.data() + pos, bytes.size() - pos);
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) systemError("append");
                pos += written;
            }
        }
        apply(a);
    }

public:
    explicit Store(const char* path)
    {
        if (!path) return;
        log = open(path, O_RDWR | O_CREAT | O_APPEND, 0600);
        if (log < 0) systemError("open log");
        if (flock(log, LOCK_EX | LOCK_NB) < 0) systemError("lock log");
        string pending;
        off_t good = 0;
        char buf[16384];
        for (;;)
        {
            auto n = read(log, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) systemError("read log");
            if (!n) break;
            pending.append(buf, n);
            size_t pos = 0;
            Args a;
            while (auto used = parse(std::string_view(pending).substr(pos), a))
            {
                apply(a);
                pos += used;
            }
            good += pos;
            pending.erase(0, pos);
        }
        // A killed writer can leave half a command at EOF.
        if (!pending.empty() && ftruncate(log, good) < 0) systemError("truncate log");
        expire();
    }

    ~Store() { if (log >= 0) close(log); }

    void expire()
    {
        auto t = now();
        while (!deadlines.empty() && deadlines.begin()->first <= t)
        {
            items.erase(deadlines.begin()->second);
            deadlines.erase(deadlines.begin());
        }
    }

    string run(Args& a)
    {
        expire();
        string& cmd = a[0];
        for (char& c : cmd) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (cmd == "PING" && a.size() == 1) return "+PONG\r\n";
        if (cmd == "PING" && a.size() == 2) return bulk(a[1]);
        if (cmd == "GET" && a.size() == 2)
        {
            auto it = items.find(a[1]);
            return it == items.end() ? "$-1\r\n" : bulk(it->second.value);
        }
        if (cmd == "SET" && a.size() == 3)
        {
            commit(a);
            return "+OK\r\n";
        }
        if (cmd == "DEL" && a.size() >= 2)
        {
            std::set<string> found;
            for (size_t i = 1; i < a.size(); ++i)
                if (items.count(a[i])) found.insert(a[i]);
            if (!found.empty()) commit(a);
            return ":" + std::to_string(found.size()) + "\r\n";
        }
        if (cmd == "EXPIRE" && a.size() == 3)
        {
            long long seconds;
            auto t = now();
            if (!number(a[2], seconds) || seconds > (std::numeric_limits<long long>::max() - t) / 1000)
                return "-ERR invalid expire time\r\n";
            if (!items.count(a[1])) return ":0\r\n";
            if (seconds <= 0) commit({"DEL", a[1]});
            else commit({"PEXPIREAT", a[1], std::to_string(t + seconds * 1000)});
            return ":1\r\n";
        }
        return "-ERR unknown command or wrong number of arguments\r\n";
    }
};
