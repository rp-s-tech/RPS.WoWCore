"""Compile both transaction retry paths against a scripted connection and a virtual clock."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


DATABASE = Path(__file__).resolve().parents[1] / "src/server/database/Database"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")

DRIVER = r"""
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#define TC_DATABASE_API
#define ASSERT assert
#define ER_LOCK_DEADLOCK 1213
using uint8 = std::uint8_t;
using uint32 = std::uint32_t;
class PreparedStatementBase {};
template<class T> class PreparedStatement;
namespace Trinity {
    template<class... Args> using FormatString = char const*;
    template<class... Args> std::string StringFormat(char const*, Args&&...);
}
#include "Transaction.h"

uint32 clockMs = 0;
uint32 getMSTime() { return clockMs; }
uint32 GetMSTimeDiffToNow(uint32 start) { return clockMs - start; }

template<class... Args>
void Log(char const* severity, char const*, char const* message, Args const&... args) {
    std::cerr << severity << ' ' << message;
    ((std::cerr << ' ' << args), ...);
    std::cerr << '\n';
}
#define TC_LOG_WARN(...) Log("WARN", __VA_ARGS__)
#define TC_LOG_ERROR(...) Log("ERROR", __VA_ARGS__)

class MySQLConnection {
public:
    std::vector<int> results;
    std::size_t calls = 0;
    std::size_t unlocks = 0;
    void Unlock() { ++unlocks; }
    int ExecuteTransaction(std::shared_ptr<TransactionBase> tx) {
        assert(!unlocks);
        assert(tx->GetSize() == 1);
        clockMs += 30000;
        auto index = calls++;
        return index < results.size() ? results[index] : results.back();
    }
};
#include "Transaction.cpp"

template<class T> using SQLTransaction = std::shared_ptr<Transaction<T>>;
template<class T> class DatabaseWorkerPool {
public:
    T* connection;
    T* GetFreeConnection() { return connection; }
    void DirectCommitTransaction(SQLTransaction<T>& transaction);
};
#include "direct.inc"

int main(int argc, char** argv) {
    MySQLConnection connection;
    bool direct = std::string(argv[1]) == "direct";
    for (int i = direct ? 2 : 1; i < argc; ++i)
        connection.results.push_back(std::stoi(argv[i]));
    auto tx = std::make_shared<Transaction<MySQLConnection>>();
    tx->Append("SELECT 1");
    if (direct) {
        DatabaseWorkerPool<MySQLConnection> pool{&connection};
        pool.DirectCommitTransaction(tx);
        std::cout << connection.unlocks << ' ' << connection.calls << ' ' << tx->GetSize() << '\n';
        return 0;
    }
    std::promise<bool> completion;
    TransactionCallback callback(completion.get_future());
    callback.AfterComplete([&](bool ok) {
        std::cout << ok << ' ' << connection.calls << ' ' << tx->GetSize() << '\n';
    });
    completion.set_value(TransactionTask::Execute(&connection, tx));
    return callback.InvokeIfReady() && !callback.InvokeIfReady() ? 0 : 1;
}
"""


@unittest.skipUnless(COMPILER, "C++20 compiler required")
class TransactionRetry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        path = Path(temp.name)
        for name in ("Transaction.cpp", "Transaction.h"):
            shutil.copyfile(DATABASE / name, path / name)
        # Compile the actual method without the rest of the worker pool or a SQL server.
        pool = (DATABASE / "DatabaseWorkerPool.cpp").read_text(encoding="utf-8")
        start = pool.index("template <class T>\nvoid DatabaseWorkerPool<T>::DirectCommitTransaction(")
        end = pool.index("\n}", start) + 2
        (path / "direct.inc").write_text(pool[start:end], encoding="utf-8")
        for name in ("Define", "DatabaseEnvFwd", "StringFormat", "Errors", "Log",
                     "MySQLConnection", "PreparedStatement", "Timer", "mysqld_error"):
            (path / (name + ".h")).touch()
        (path / "driver.cpp").write_text(DRIVER, encoding="utf-8")
        cls.driver = path / "retry.exe"
        if Path(COMPILER).name.lower() == "cl.exe":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", "/Fe:retry.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-pthread", "-I.", "-o", "retry.exe"]
        subprocess.run([COMPILER, *flags, "driver.cpp"], cwd=path, check=True, timeout=60)

    def execute(self, *results):
        run = subprocess.run([self.driver, *map(str, results)], capture_output=True, text=True,
                             check=True, timeout=5)
        # Callback status (direct: unlock count), attempts, statements remaining before destruction.
        return tuple(map(int, run.stdout.split())), run.stderr.splitlines()

    def test_deadlock_then_terminal_error_stops_and_cleans_up(self):
        for code in (1062, 1205, -1):
            with self.subTest(error=code):
                result, log = self.execute(1213, code, 0)
                self.assertEqual(result, (0, 2, 0))
                self.assertEqual(len(log), 1)
                self.assertTrue(log[0].startswith("ERROR "))
                self.assertIn(f" {code} ", log[0])
                self.assertNotIn("Fatal deadlocked", log[0])

    def test_deadlocks_can_recover(self):
        self.assertEqual(self.execute(0), ((1, 1, 1), []))
        self.assertEqual(self.execute(1062), ((0, 1, 0), []))
        self.assertEqual(self.execute(1213, 0), ((1, 2, 1), []))
        result, log = self.execute(1213, 1213, 0)
        self.assertEqual(result, (1, 3, 1))
        self.assertEqual([line.split()[0] for line in log], ["WARN"])

    def test_persistent_deadlock_exhausts_the_existing_retry_window(self):
        # The retry clock starts after the first failed call. Try at 0, 30 and 60 s.
        result, log = self.execute(1213)
        self.assertEqual(result, (0, 4, 0))
        self.assertEqual([line.split()[0] for line in log], ["WARN", "WARN", "WARN", "ERROR"])
        self.assertIn("deadlock", log[-1].lower())

    def test_direct_commit_stops_on_changed_error_and_unlocks_once(self):
        for code in (1062, 1205, -1):
            with self.subTest(error=code):
                self.assertEqual(self.execute("direct", 1213, code, 0)[0], (1, 2, 0))
                self.assertEqual(self.execute("direct", 1213, 1213, code, 0)[0], (1, 3, 0))

    def test_direct_commit_preserves_cleanup_and_five_retry_limit(self):
        self.assertEqual(self.execute("direct", 0)[0], (1, 1, 1))
        self.assertEqual(self.execute("direct", 1062)[0], (1, 1, 0))
        self.assertEqual(self.execute("direct", 1213, 0)[0], (1, 2, 0))
        self.assertEqual(self.execute("direct", 1213, 1213, 0)[0], (1, 3, 0))
        self.assertEqual(self.execute("direct", 1213)[0], (1, 6, 0))


if __name__ == "__main__":
    unittest.main()
