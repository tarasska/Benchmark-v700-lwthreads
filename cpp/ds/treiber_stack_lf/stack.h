#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace balance {

// A single Treiber stack for the balance experiment. No internal yields.
// Each logical client appends to its own storage, even after migration.
// deque keeps element addresses stable. Published nodes are immutable and
// never reused. All storage is released after the clients have joined.
class TreiberStack {
    struct Node {
        int64_t key;
        Node* next;
    };
    struct alignas(128) Storage {
        std::deque<Node> nodes;
    };

    std::vector<Storage> storage;
    alignas(128) std::atomic<Node*> top{nullptr};

public:
    explicit TreiberStack(int clients) : storage(clients) {}

    std::unique_ptr<int64_t> push(int id, int64_t key) {
        Node& node = storage[id].nodes.emplace_back(Node{key, top.load(std::memory_order_relaxed)});
        while (!top.compare_exchange_weak(node.next, &node, std::memory_order_release,
                                          std::memory_order_relaxed)) {}
        return std::make_unique<int64_t>(key);
    }

    std::unique_ptr<int64_t> pop(int) {
        Node* node = top.load(std::memory_order_acquire);
        while (node) {
            if (top.compare_exchange_weak(node, node->next, std::memory_order_acq_rel,
                                          std::memory_order_acquire))
                return std::make_unique<int64_t>(node->key);
        }
        return nullptr;
    }
};

} // namespace balance
