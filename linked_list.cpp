#include <iostream>
#include <string>
#include <atomic>
#include <memory>
#include <vector>
#include <optional>

constexpr size_t MAX_HAZARD_POINTERS_PER_THREAD = 3;
constexpr size_t HP_ENQUEUE_EXPECTED_TAIL_IDX = 0;
constexpr size_t HP_DEQUEUE_EXPECTED_HEAD_IDX = 1;
constexpr size_t HP_DEQUEUE_EXPECTED_NEXT_IDX = 2;

std::atomic<int> num_threads{1};

template <typename T>
struct Node {
	T val{};
	std::atomic<Node*> next{nullptr};
	std::atomic<bool> active{true};

	Node() noexcept = default;
	Node(T val_) noexcept : val(val_) {}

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
	using hazard_pointers_t = std::array<std::atomic<queue_node_t>, MAX_HAZARD_POINTERS_PER_THREAD>; // array of atomic pointers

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
			hazard_pointers_t hazard_pointers{};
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
					expected_next = expected_tail->next.load();
					if (!expected_next) {
						if (!expected_tail->next.compare_exchange_strong(expected_next, node)) {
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

		static bool protect(queue_node_t const& queue_node, const size_t& idx, Node<hazard_pointers_t>*const& node) {
			if (idx >= MAX_HAZARD_POINTERS_PER_THREAD || !queue_node || !node) return false;
			node->val[idx].store(queue_node);
			return true;
		}

		static bool reset(const size_t& idx, Node<hazard_pointers_t>*const& node) {
			if (idx >= MAX_HAZARD_POINTERS_PER_THREAD || !node) return false;
			node->val[idx].store(queue_node_t());
			return true;
		}

		static queue_node_t get_queue_node_at(const size_t& idx, Node<hazard_pointers_t>*const& node) {
			return node->val[idx];
		}


		static bool retire(const queue_node_t& queue_node, std::vector<queue_node_t>& retirees) {
			if (!queue_node) return false;
			retirees.push_back(queue_node);
			if (retirees.size() >= num_threads.load() * MAX_HAZARD_POINTERS_PER_THREAD * 2) {
				// trigger scan and cleanup
				std::unordered_set<queue_node_t> to_delete;
				for (const queue_node_t& n : retirees) {
					Node<hazard_pointers_t>* curr = head;
					bool in_use = false;
					while (curr) {
						if (curr->active.load()) {
							for (size_t i=0; i<MAX_HAZARD_POINTERS_PER_THREAD; i++) {
								if (curr->val[i].load() == n) {
									in_use = true;
									break;
								}
							}
						}
						curr = curr->next;
					}
					if (!in_use) {
					}
				}
				std::erase_if(retirees, )
			}
			return true;
		}

};


template <typename U>
class Queue {
	private:
		using node_t = Node<U>*;
		using hazard_pointers_t = std::array<std::atomic<node_t>, MAX_HAZARD_POINTERS_PER_THREAD>;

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

		void enqueue(const U& val, Node<hazard_pointers_t>*const& hp_node) {
			node_t new_node = new Node<U>(val);
			bool enqueued = false;
			while (!enqueued) {
				enqueued = true;
				if (HazardPointer<U>::protect(tail.load(), HP_ENQUEUE_EXPECTED_NEXT_IDX, hp_node)) {
					expected_tail = HazardPointer<U>::get_queue_node_at(HP_ENQUEUE_EXPECTED_NEXT_IDX, hp_node);
					if (tail.load() != expected_tail) {
						HazardPointer.reset(HP_ENQUEUE_EXPECTED_NEXT_IDX, hp_node);
						enqueued = false;
						continue;
					}
				}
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

		bool dequeue(U& out_val, Node<hazard_pointers_t>*const& hp_node, std::vector<node_t>& retirees) {
			while (true) {
				node_t expected_head;
				node_t expected_next;
				if (HazardPointer<U>::protect(head.load(), HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node)) {
					expected_head = HazardPointer<U>::get_queue_node_at(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
					// expected head is now safe from deletion
					if (head.load() != expected_head) {
					// expected head dequeued (deletion next step if not registered as hazard pointer)
					// if it happened before announce as hazard pointer, its deleted
					// if it happened after, its not deleted, but its not updated head anyway
						HazardPointer<U>::reset(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
						continue;
					};
				} else {
					return false;
				}
				
				if (HazardPointer<U>::protect(expected_head->next.load(), HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node)) {
					expected_next = HazardPointer<U>::get_queue_node_at(HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node);
					if (expected_head->next.load() != expected_next) {
						HazardPointer<U>::reset(HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node);
						continue;
					};
				} else {
					return false;
				}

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
					HazardPointer<U>::retire(expected_head, retirees);
					return true;
				};
			}
		}
};

int main() {
	
}