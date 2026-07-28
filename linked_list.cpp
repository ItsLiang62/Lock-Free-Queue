#include <iostream>
#include <string>
#include <atomic>
#include <memory>

template <typename T>
struct Node {
	T val;
	std::atomic<Node*> next;

	Node() noexcept : val(T{}), next(nullptr) {}
	Node(T val_) noexcept : val(val_), next(nullptr) {}
};

template <typename U>
class Queue {
	private:
		using node_t = Node<U>*;

		std::atomic<node_t> head{new Node<U>()};
		std::atomic<node_t> tail{head.load()};

	public:
		~Queue() {
			node_t curr = head.load();

			while (curr) {
				node_t next = curr->next.load();
				delete curr;
				curr = next;
			}
		}

		void enqueue(const U& val) {
			node_t new_node = new Node<U>(val);
			bool enqueued = false;
			while (!enqueued) {
				enqueued = true;
				node_t expected_tail = tail.load();
				node_t expected_next = expected_tail->next.load();

				if (expected_next == nullptr) {
					// if next also null, set as new node
					if (!expected_tail->next.compare_exchange_strong(expected_next, new_node)) {
						enqueued = false;
					} 
				} else {
					// stale expected tail (updated next was loaded)
					enqueued = false;
				}
				// result: expected next is written and up to date

				// update tail
				if (enqueued) {
					tail.compare_exchange_strong(expected_tail, new_node);
				} else {
					tail.compare_exchange_strong(expected_tail, expected_next);
				}
			}
		} 

		bool dequeue(U& out_val) {
			while (true) {
				node_t expected_head = head.load();
				node_t expected_next = expected_head->next.load();
				node_t expected_tail = tail.load();

				if (expected_head == expected_tail) {
					// queue is empty
					if (!expected_next) return false;

					// update tail to prevent delete before enqueuer evaluate
					tail.compare_exchange_strong(expected_tail, expected_next);
					continue;
				}
				out_val = expected_next->val;
				// no dequeue can occur until here
				if (head.compare_exchange_strong(expected_head, expected_next)) {
					delete expected_head;
					return true;
				};
			}
		}
};

int main() {
	
}