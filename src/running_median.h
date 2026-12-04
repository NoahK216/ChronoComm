#ifndef RUNNING_MEDIAN_H
#define RUNNING_MEDIAN_H

#ifdef __cplusplus
extern "C" {
#endif

typedef double key_type;
typedef struct RunningMedianState *RunningMedian;

// Fixed capacity sliding median. Values must be finite. Creation returns NULL
// for invalid capacity or allocation failure; insertion never allocates.
RunningMedian running_median_create(int nItems);
void running_median_destroy(RunningMedian m);
void running_median_insert(RunningMedian m, key_type v);
// Empty median is 0. Samples are contiguous, but not necessarily chronological.
key_type get_running_median(RunningMedian m);
int running_median_count(RunningMedian m);
const key_type *running_median_data(RunningMedian m);

#ifdef __cplusplus
}
#endif

#endif /* RUNNING_MEDIAN_H */
