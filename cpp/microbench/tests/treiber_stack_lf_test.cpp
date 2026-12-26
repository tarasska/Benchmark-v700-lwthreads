#include "ds/treiber_stack_lf/stack.h"
#include <algorithm>
#include <cassert>
#include <thread>
#include <vector>

int main() {
    constexpr int clients = 8;
    constexpr int pushes = 20000;
    balance::TreiberStack stack(clients);
    assert(!stack.pop(0));
    stack.push(0, 3);
    stack.push(1, 4);
    assert(*stack.pop(0) == 4);
    assert(*stack.pop(1) == 3);

    // A client has one writer, but its nodes can be read by any contender.
    std::vector<std::vector<int64_t>> popped(clients);
    std::vector<std::thread> threads;
    for (int id = 0; id < clients; ++id) {
        threads.emplace_back([&, id] {
            for (int i = 0; i < pushes; ++i) {
                stack.push(id, id * pushes + i);
                if (i % 3 != 0) {
                    auto value = stack.pop(id);
                    assert(value);
                    popped[id].push_back(*value);
                }
            }
        });
    }
    for (auto& thread : threads) thread.join();
    std::vector<int64_t> values;
    for (const auto& batch : popped) values.insert(values.end(), batch.begin(), batch.end());
    while (auto value = stack.pop(0)) values.push_back(*value);
    std::sort(values.begin(), values.end());
    assert(values.size() == clients * pushes);
    for (int i = 0; i < clients * pushes; ++i) assert(values[i] == i);
}
