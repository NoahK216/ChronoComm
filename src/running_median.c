// Copyright (c) 2011 ashelly.myopenid.com under
// <http://w...content-available-to-author-only...e.org/licenses/mit-license>

#include "running_median.h"
#include <stdint.h>
#include <stdlib.h>

struct RunningMedianState {
  key_type *data; // circular queue of values
  int *pos;       // index into `heap` for each value
  int *heap;      // max/median/min heap holding indexes into `data`.
  int count;      // initialized values, capped at N
  int N;          // allocated size.
  int idx;        // position in circular queue
  int minCt;      // count of items in min heap
  int maxCt;      // count of items in max heap
};

/*--- Helper Functions ---*/

// returns 1 if heap[i] < heap[j]
static inline int mmless(RunningMedian m, int i, int j) {
  return (m->data[m->heap[i]] < m->data[m->heap[j]]);
}

// swaps items i&j in heap, maintains indexes
static inline int mmexchange(RunningMedian m, int i, int j) {
  int t = m->heap[i];
  m->heap[i] = m->heap[j];
  m->heap[j] = t;
  m->pos[m->heap[i]] = i;
  m->pos[m->heap[j]] = j;
  return 1;
}

// swaps items i&j if i<j;  returns true if swapped
static inline int mmCmpExch(RunningMedian m, int i, int j) {
  return (mmless(m, i, j) && mmexchange(m, i, j));
}

// Sift through a hole: move one index per level, then place the saved item.
// Every move also maintains the inverse position map.
static void min_sort_down(RunningMedian m, int i) {
  int item = m->heap[i];
  key_type value = m->data[item];
  for (int child = i * 2; child <= m->minCt; child = i * 2) {
    if (child < m->minCt && mmless(m, child + 1, child)) {
      ++child;
    }
    if (!(m->data[m->heap[child]] < value)) {
      break;
    }
    m->heap[i] = m->heap[child];
    m->pos[m->heap[i]] = i;
    i = child;
  }
  m->heap[i] = item;
  m->pos[item] = i;
}

static void max_sort_down(RunningMedian m, int i) {
  int item = m->heap[i];
  key_type value = m->data[item];
  for (int child = i * 2; child >= -m->maxCt; child = i * 2) {
    if (child > -m->maxCt && mmless(m, child, child - 1)) {
      --child;
    }
    if (!(value < m->data[m->heap[child]])) {
      break;
    }
    m->heap[i] = m->heap[child];
    m->pos[m->heap[i]] = i;
    i = child;
  }
  m->heap[i] = item;
  m->pos[item] = i;
}

// Includes the median at index zero; returns true if it was reached.
static inline int min_sort_up(RunningMedian m, int i) {
  int item = m->heap[i];
  key_type value = m->data[item];
  while (i > 0 && value < m->data[m->heap[i / 2]]) {
    m->heap[i] = m->heap[i / 2];
    m->pos[m->heap[i]] = i;
    i /= 2;
  }
  m->heap[i] = item;
  m->pos[item] = i;
  return i == 0;
}

static inline int max_sort_up(RunningMedian m, int i) {
  int item = m->heap[i];
  key_type value = m->data[item];
  while (i < 0 && m->data[m->heap[i / 2]] < value) {
    m->heap[i] = m->heap[i / 2];
    m->pos[m->heap[i]] = i;
    i /= 2;
  }
  m->heap[i] = item;
  m->pos[item] = i;
  return i == 0;
}

/*--- Public Interface ---*/

// Create one allocation containing the state, samples, and heap indexes.
RunningMedian running_median_create(int nItems) {
  const size_t bytes_per_item = sizeof(key_type) + 2 * sizeof(int);
  if (nItems <= 0 ||
      (size_t)nItems > (SIZE_MAX - sizeof(struct RunningMedianState)) /
                          bytes_per_item) {
    return NULL;
  }
  size_t size = sizeof(struct RunningMedianState) +
                (size_t)nItems * bytes_per_item;
  RunningMedian m = (RunningMedian)malloc(size);
  if (!m) {
    return NULL;
  }
  m->data = (key_type *)(m + 1);
  m->pos = (int *)(m->data + nItems);
  m->heap = m->pos + nItems + (nItems / 2); // points to middle of storage.
  m->N = nItems;
  m->count = 0;
  m->minCt = m->maxCt = m->idx = 0;
  while (nItems--) // set up initial heap fill pattern: median,max,min,max,...
  {
    m->pos[nItems] = (nItems / 2 + (nItems & 1)) * ((nItems & 1) ? -1 : 1);
    m->heap[m->pos[nItems]] = nItems;
  }
  return m;
}

// Inserts item, maintains median in O(lg nItems)
void running_median_insert(RunningMedian m, key_type v) {
  int p = m->pos[m->idx];
  // An initial slot has no previous value. Do not read uninitialized storage.
  key_type old = m->count == m->N ? m->data[m->idx] : v;
  if (m->count < m->N) {
    ++m->count;
  }
  m->data[m->idx] = v;
  if (++m->idx == m->N) {
    m->idx = 0;
  }
  if (p > 0) // new item is in minHeap
  {
    if (m->minCt < (m->N - 1) / 2) {
      m->minCt++;
    } else if (v > old) {
      min_sort_down(m, p);
      return;
    }
    if (min_sort_up(m, p) && mmCmpExch(m, 0, -1)) {
      max_sort_down(m, -1);
    }
  } else if (p < 0) // new item is in maxheap
  {
    if (m->maxCt < m->N / 2) {
      m->maxCt++;
    } else if (v < old) {
      max_sort_down(m, p);
      return;
    }
    if (max_sort_up(m, p) && m->minCt && mmCmpExch(m, 1, 0)) {
      min_sort_down(m, 1);
    }
  } else // new item is at median
  {
    if (m->maxCt && max_sort_up(m, -1)) {
      max_sort_down(m, -1);
    }
    if (m->minCt && min_sort_up(m, 1)) {
      min_sort_down(m, 1);
    }
  }
}

// returns median item (or average of 2 when item count is even)
key_type get_running_median(RunningMedian m) {
  if (!m->count) {
    return 0.0;
  }
  key_type v = m->data[m->heap[0]];
  if (m->minCt < m->maxCt) {
    v = 0.5 * v + 0.5 * m->data[m->heap[-1]];
  }
  return v;
}

void running_median_destroy(RunningMedian m) { free(m); }

int running_median_count(RunningMedian m) { return m->count; }

const key_type *running_median_data(RunningMedian m) { return m->data; }
