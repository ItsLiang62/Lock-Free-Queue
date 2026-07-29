#include <iostream>
#include <string>
#include <atomic>
#include <memory>
#include <vector>
#include <optional>

template <typename T>
struct Node {
	T val;
	std::atomic<Node*> next;
	std::atomic<bool> active = true;

	Node(T val_) noexcept : val(val_), next(nullptr) {}

	bool use_if_inactive() {
		bool is_active = active.load();
		if (!is_active) {
			return active.compare_exchange_weak(is_active, true);
		}
		return false;
	}

	void deactivate() {
		active.store(false);
	}
};

template <typename U>
class HazardPointer {
	using queue_node_t = Node<U>*; // pointer
	using hazard_pointers_t = std::vector<queue_node_t>; // vector of pointers

	private:
	
	public:
		// head for read, tail for O(1) append
		std::atomic<Node<hazard_pointers_t>*> head = nullptr;
		std::atomic<Node<hazard_pointers_t>*> tail = nullptr;

		Node<hazard_pointers_t>* get_node() noexcept {

			// try recycle node
			Node<hazard_pointers_t>* node = head.load();
			while (node) {
				if (node->use_if_inactive()) {
					return node;
				}
				node = node->next;
			}

			// create new node
			hazard_pointers_t hazard_pointers;
			hazard_pointers.reserve(2); // optimize n push backs
			node = new Node<hazard_pointers_t>(hazard_pointers);

			Node<hazard_pointers_t>* expected_head = head.load();
			if (!expected_head) {
				if (head.compare_exchange_strong(expected_head, node)) {
					tail.compare_exchange_strong(expected_head, head);
				};
			} else {
				Node<hazard_pointers_t>* expected_tail;
				Node<hazard_pointers_t>* expected_next;

				bool append = false;
				while (!append) {
					expected_tail = tail.load();
					if (!expected_tail) {
						// head is written but tail is not written
						// help update tail to head
						tail.compare_exchange_strong(expected_tail, head);
						continue;
					}
					expected_next = expected_tail->next;
					if (!expected_next) {
						if (!expected_tail->next.compare_exchange_stromg(expected_next, node)) {
							// help update tail if old tail next is written but tail is still old tail (tail not updated)
							tail.compare_exchange_strong(expected_tail, expected_next);
							continue;
						}
						append = true;
					} else {
						tail.compare_exchange_strong(expected_tail, expected_next);
					}
				}
				tail.compare_exchange_strong(expected_tail, node);
			}

			return node;
		}

		~HazardPointer() {
			Node<hazard_pointers_t>* curr = head.load();
			while (curr) {
				Node<hazard_pointers_t>* next = curr->next;
				delete curr;
				curr = next;
			}
		}

		bool protect(Node<U>& queue_node, Node<hazard_pointers_t>*const& node) {
			if (!node) return false;
			node->val.push_back(&queue_node);
			return true;
		}

		bool protect(Node<U>*const& queue_node, Node<hazard_pointers_t>*const& node) {
			if (!queue_node || !node) return false;
			node->val.push_back(queue_node);
			return true;
		}

		bool reset(Node<U>*const& queue_node, Node<hazard_pointers_t>*const& node) {
			if (!queue_node || !node) return false;
			std::erase(node->val, queue_node);
			return true;
		}




};


template <typename U>
class Queue {
	private:
		using node_t = Node<U>*;

		std::atomic<node_t> head;
		std::atomic<node_t> tail;


	public:
		Queue(U dummy_val) : head(new Node<U>(dummy_val)), tail(head.load()) {}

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