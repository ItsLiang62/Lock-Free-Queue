#include <iostream>
#include <string>
#include <atomic>
#include <memory>
#include <vector>
#include <optional>
#include <unordered_set>
#include <array>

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
	using hazard_pointers_t = std::array<std::atomic<queue_node_t>, MAX_HAZARD_POINTERS_PER_THREAD>*; // array of atomic pointers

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
			// allocate array on the heap to preserve it after function ends
			hazard_pointers_t hazard_pointers = new std::array<std::atomic<queue_node_t>, MAX_HAZARD_POINTERS_PER_THREAD>{};
			node = new Node<hazard_pointers_t>(hazard_pointers);

			// flow:
			// update tail only, update head only when head is null
			// if head updated from null to valid, tail must follow before any further appends
			// head is always either null or valid constant

			Node<hazard_pointers_t>* expected_head = head.load();

			if (!expected_head) {
				// update head if null
				if (head.compare_exchange_strong(expected_head, node)) {
					// tail follows (might complete already by other threads using logic below)
					tail.compare_exchange_strong(expected_head, node);
				};
			} else {
				Node<hazard_pointers_t>* expected_tail;
				Node<hazard_pointers_t>* expected_next;

				bool append = false;
				while (!append) {
					expected_tail = tail.load();
					if (!expected_tail) {
						// head is written but tail is still null
						// help update null tail to head
						tail.compare_exchange_strong(expected_tail, node);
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
				Node<hazard_pointers_t>* next = curr->next.load();
				delete curr->val;
				delete curr;
				curr = next;
			}
		}

		static bool protect(queue_node_t const& queue_node, const size_t& idx, Node<hazard_pointers_t>*const& node) {
			if (idx >= MAX_HAZARD_POINTERS_PER_THREAD || !queue_node || !node) return false;
			(*node->val)[idx].store(queue_node);
			return true;
		}

		static bool reset(const size_t& idx, Node<hazard_pointers_t>*const& node) {
			if (idx >= MAX_HAZARD_POINTERS_PER_THREAD || !node) return false;
			(*node->val)[idx].store(queue_node_t());
			return true;
		}

		static queue_node_t get_queue_node_at(const size_t& idx, Node<hazard_pointers_t>*const& node) {
			return (*node->val)[idx];
		}


		bool retire(const queue_node_t& queue_node, std::vector<queue_node_t>& retirees) const {
			if (!queue_node) return false;
			retirees.push_back(queue_node);
			if (retirees.size() >= num_threads.load() * MAX_HAZARD_POINTERS_PER_THREAD * 2) {
				// trigger scan and cleanup
				std::unordered_set<queue_node_t> to_delete;
				for (const queue_node_t& n : retirees) {
					Node<hazard_pointers_t>* curr = head.load();
					bool in_use = false;
					while (curr) {
						if (curr->active.load()) {
							for (size_t i=0; i<MAX_HAZARD_POINTERS_PER_THREAD; i++) {
								if ((*curr->val)[i].load() == n) {
									in_use = true;
									break;
								}
							}
							if (in_use) break;
						}
						curr = curr->next;
					}
					if (!in_use) {
						to_delete.insert(n);
					}
				}
				std::erase_if(retirees, [&to_delete](queue_node_t retiree){return to_delete.contains(retiree);});
				for (queue_node_t n : to_delete) delete(n);
			}
			return true;
		}

};


template <typename V>
class Queue {
	private:
		using node_t = Node<V>*;
		using hazard_pointers_t = std::array<std::atomic<node_t>, MAX_HAZARD_POINTERS_PER_THREAD>*;

		std::atomic<node_t> head;
		std::atomic<node_t> tail;


	public:
		Queue(V) dummy_val : head(new Node<V>(dummy_val)), tail(head.load()) {}

		~Queue() {
			node_t curr = head.load();

			while (curr) {
				node_t next = curr->next.load();
				delete curr;
				curr = next;
			}
		}

		void enqueue(const V& val, Node<hazard_pointers_t>*const& hp_node) {
			node_t new_node = new Node<V>(val);
			bool enqueued = false;
			while (!enqueued) {
				HazardPointer<V>::reset(HP_ENQUEUE_EXPECTED_TAIL_IDX, hp_node);

				enqueued = true;
				node_t expected_tail;
				if (HazardPointer<V>::protect(tail.load(), HP_ENQUEUE_EXPECTED_TAIL_IDX, hp_node)) {
					expected_tail = HazardPointer<V>::get_queue_node_at(HP_ENQUEUE_EXPECTED_TAIL_IDX, hp_node);
					if (tail.load() != expected_tail) {
						enqueued = false;
						continue;
					}
				} else {
					continue;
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
			HazardPointer<V>::reset(HP_ENQUEUE_EXPECTED_TAIL_IDX, hp_node);
		} 

		bool dequeue(V& out_val, Node<hazard_pointers_t>*const& hp_node, std::vector<node_t>& retirees, const HazardPointer<V>& hp_node_manager) {
			while (true) {
				HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
				HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node);

				node_t expected_head;
				if (HazardPointer<V>::protect(head.load(), HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node)) {
					expected_head = HazardPointer<V>::get_queue_node_at(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
					// expected head is now safe from deletion
					if (head.load() != expected_head) {
					// expected head dequeued (deletion next step if not registered as hazard pointer)
					// if it happened before announce as hazard pointer, its deleted
					// if it happened after, its not deleted, but its not updated head anyway
						continue;
					};
				} else {
					continue;
				}
				
				node_t expected_next = expected_head->next.load();
				if (HazardPointer<V>::protect(expected_next, HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node)) {
					// expected next is now safe from deletion
					if (head.load() != expected_head) {
						// expected head dequeued (but protected) causing
						// expected next might be dequeued (deletion next step if not registered as hazard pointer)
						// if expected next dequeued before announce as hazard pointer, its deleted
						// if expected next dequeued after, its not deleted, but its not updated anyway
						
						// incorrect to check if expected next is updated
						// if expected next is not updated, it doesn't mean it is dequeued / might be deleted
						// its dequeue status depends on whether expected head is dequeued
						continue;
					};
				} else {
					if (expected_next) continue;
					// failed to protect but if its because expected next is null, its valid no-op
				}

				node_t expected_tail = tail.load();

				if (expected_head == expected_tail) {
					// queue is empty
					if (!expected_next) {
						HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
						HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node);
						return false;
					}

					// update tail to prevent delete before enqueuer evaluate
					tail.compare_exchange_strong(expected_tail, expected_next);
					continue;
				}
				out_val = expected_next->val;
				// no dequeue can occur until here
				if (head.compare_exchange_strong(expected_head, expected_next)) {
					hp_node_manager.retire(expected_head, retirees);
					HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_HEAD_IDX, hp_node);
					HazardPointer<V>::reset(HP_DEQUEUE_EXPECTED_NEXT_IDX, hp_node);
					return true;
				};
			}
		}
};

int main() {
	
}