# CSE 511 Project 2: Distributed Threads with Distributed Shared Memory System

**(Due by December 10th by 11:59PM - NO EXTENSIONS WILL BE GIVEN!)**

<u>Please direct all your project-related questions/clarifications to the TAs, either in person or by email.</u>

<u>Any Violations of Academic Integrity will be dealt with seriously. Please see the Academic Integrity Statement at the end of this document.</u>

In this project, you will take the system you implemented in the prior project and migrate/move specific parts of the global data and heap segments as well, and implement a sequentially consistent shared memory system across the threads running on different machines. Additionally you will implement mutual exclusion locks between these threads, and a Map-Reduce (MR) framework that leverages your underlying shared memory system to enable MR programs. The communication that this project requires to implement these mechanisms should use the gRPC framework that is a part of Linux (in lab W135). This project has four components, and it may be prudent to proceed in the same order.

1. Distributed Mutex Locks
2. Distributed Shared Memory System
3. Map-Reduce frame work
4. K means on Map-Reduce

The input file node_list.txt will have a list of machines where your program should run with each line containing a machine name. Except the machine specified in the last line, the remaining denote machines where your threads should run. The machine specified in the last line will need to run the directory server (explained later).

## Description

### 1. Distributed Mutex Locks

The first component of the project requires you to build distributed mutex locks using the [Ricart-Agrawala algorithm (https://dl.acm.org/citation.cfm?id=358537)](https://dl.acm.org/citation.cfm?id=358537). Please note that this algorithm is meant for synchronizing activities running on multiple machines. Hence, you need only one activity at most on each machine participate in each lock. If, for whatever reason, multiple threads on that node/machine need to participate in this lock, they would use pthread locks between themselves and only one of them would need to participate in this algorithm. Specifically, you need to implement the following functions:

* **void psu_init_lock(unsigned int lockno);**
  * This function will create the lock specified by lockno. Here you can assume that all nodes will participate in the locking mechanism.
* **void psu_mutex_lock(lockno)**
  * Synchronous function call to acquire a lock. Returns when it has acquired the lock.
* **void psu_mutex_unlock(lockno);**
  * Synchronous function call to release a lock. Returns when lock release is successful.

You need to implement these using gRPC. For instance, the psu_mutex_lock, will invoke the recv_request() of the destination (as discussed in class/slides) to send out its request for the critical section.

### 2. Distributed Shared Memory System

The second component of the project is to build a Distributed Shared Memory system having an invalidation based 3-state protocol (Invalid, Read-Only, Read-Write states at each node) while providing a sequentially-consistent memory model. One node/machine in your distributed system (last line of the input file) will be dedicated as a Directory Server (centralized). Anyone needing to access the directory for any shared virtual page will need to make RPC calls to communicate with this entity.

Apart from the stack which you (already) carried along with the thread in the first project, we now want to make parts of the data and heap as shared as well between the threads, regardless of where they are running. To do this, (which will be page aligned) the part of the data segment that is shared will be explicitly marked using the **psu_dsm_register_datasegment(void\* psu_ds_start, size_tpsu_ds_size)**. Similarly all heap allocations that are shared will be explicitly made using **void \* psu_dsm_malloc(char\* name, size_t size)**.

Threads will performing normal loads and stores on these regions - *there will be no explicit function calls to access shared memory locations*. You should automatically ensure that appropriate access controls (loads/stores to Invalid pages and stores to Read-Only pages) are appropriately regulated and performed, ensuring that the number of exceptions incurred is minimal. If the actions cannot proceed because of the page state, you will need to go to the directory and perform the appropriate coherence actions as explained in class. The thread should resume execution seamlessly as if there was no interruption to its execution. The DSM system should obey a sequentially consistent memory model.

Specifically, you need to implement/leverage the following interfaces for your DSM functionality:

* **psu_dsm_ptr_t psu_dsm_malloc( char\* name, size_t size);**
  * Should allocate the specified number of bytes in the heap that will be shared amongst the threads.
  * name: Refers to the shared location for uniformity across all nodes. If the name is already allocated on the DSM (whether local or remote), it returns the shared ptr to the already allocated location (with proper coherence/consistency protocols in place). If the name is un-allocated, it creates new space, and returns a pointer to the newly allocated memory location.
  * size: Refers to the size of the given location.
* **void psu_dsm_register_datasegment(void\* psu_ds_start, size_tpsu_ds_size);**
  * Registers this region as globally shared across distributed threads.
  * void\* psu_ds_start;
    * This variable, provided to you, points to the start of the segment and will be page aligned.
  * size_t psu_ds_size;
    * This variable, provided to you, gives the size of this segment.

### 3. Map-Reduce Framework

On top of the above DSM system, we would like to create a distributed Map Reduce framework across the threads on different machines. Towards this, you need to implement the following interfaces:

* **void psu_mr_setup(unsigned int nthreads)**
  * This function is to perform any initialization needed for your MR implementation, with the number of threads (equal for mappers and reduces) given as a parameter.
* **void psu_mr_map(void\* (\*map_fp)(void\*, void\*), void \*inpdata, void \*opdata)**
  * This function takes a function pointer of the map function that needs to be invoked by each of the threads performing MR. The input to this map function is given as the 2nd argument. For instance, the input of the text for a Word Count application would be pointed to by the 2nd argument. The output of word counts (i.e. a byte stream of the word and its count that are each separated by a special DELIMITER character) from the Map phase by each thread is returned by the 2nd argument - ordered based on the machine ids in the list of machines provided.
* **void psu_mr_reduce(void\* (\*reduce_fp)(void\*, void\*), void \*ipdata, void \*opdata)**
  * This function takes the a function pointer of the reduce function that needs to be invoked by each of the threads performing MR. The input to this reduce function is given as the 2nd argument. For instance, the output of Map phase of concatenated histograms of word counts of individual mappers is given in this 2nd argument to the reduce function. The 3rd argument gives the final result out of the reduce.

Note that the psu_mr_map() and psu_mr_reduce() routines should return back only when all the mappers/reducers have finished executing the corresponding function. While on a single machine, pthread_join() may have been available to make this implementation easier, we do not have such a readily available mechanism when these threads are running on different machines. Hence, to ensure all threads finish executing the functions before returning, you need to implement what is known as a "barrier()" functionality. Essentially, any thread calling the barrier() would return from it only when all threads have called this function. For this implementation, create a globally shared variable that gets initialized to the number of threads which will participate in this barrier. As each thread calls this function, the count should be decremented and the thread will wait until the count gets to 0 (i.e. the last thread has decremented). Please note that decrementing requires a critical section and you will have to use Part 1 of the project to implement this critical section.

We have provided a toy example for count map_reduce based word count. This runs on a single node, where mapper threads and reducer threads are implemented using pthreads and pthread_join() is used for a barrier. You can extend this to work on multiple nodes with your DSM and barrier() implementations.

### 4. kmeans on Map Reduce

In this part of the project, you will need to use the interface functions that you implemented in part (3) to solve a k-means problem. For this, you need to write the map_kmeans() and reduce_kmeans() functions, with the input file of the set of points being made available to you. You need to figure out what data to allocate that needs to be shared, with subsequent accesses to these going through the DSM system. Specifically you need to implement these 2 functions for this application.

* **void\* map_kmeans(void \*inpdata, void \*opdata)**
  * map_kmeans() function, calculates the distance between the centroid and the data point.
* **void\* reduce_kmeans(void \*inpdata, void \*opdata)**
  * reduce_kmeans() calculates the new centroid and prints it.

You can use the psu_mr_map() and psu_mr_reduce() functions which are implemented in part (3), to call these functions by giving map_kmeans() and reduce_kmeans() functions as arguments. . You can also reuse the barrier() function developed in part (3).

Note that, typically k means is run for several iterations. However, here we are interested in running k means for just one iteration. Also you can assume the number of centroid points is 4.

Input is given in the following format:  
Line 1 specifies number of points (n).  
Line 2 specifies number of centroids(c).  
Line 3 onwards, n lines represents the points.  
After n points, c lines of initial centroid points are given.

In the final output.txt,  
There are c lines representing the centroids after the iterations.

---

## Additional Requirement when Implementing the Above Functionalities

Whenever an RPC call is made, the RPC routine should print to a separate file rpc-log-file*.txt

"----RPC call from \<sender-machine-name\> to \<receiver-machine-name\> for \<function-name\> with arguments %d (or %p) ----" before performing the function.

The line is quite explanatory on what the different fields to be printed are. \<function-name\> is the name of the RPC function being called. The %p is used whenever it is a RPC in the DSM system for print out VP addresses. The %d could be used in some other functions (e.g. mutexlock/unlock to specify locknos).

This will be used to verify all the communication that happens between the machines in your implementation. This information will also be useful to you for debugging your code since gdb will not work across machines!

---

## User/Test Programs

### Application 1: Sequential Consistency Check

Example 1 has the following structure:

| P1 | P2 |
| --- | --- |
| `a=1;`<br>`flag=1;` | `while (flag==0);`<br>`print A;` |

Both a and flag are initialized to 0, the output of P2 has to be 1 and NOT 0. This serves as a basic check for the sequential consistency of your DSM system. See consist.pptx slides for more information.

Example 2 has the following structure:

| P1 | P2 | P3 |
| --- | --- | --- |
| `a = 1;` | `while ( a==0)`<br>&nbsp;&nbsp;`;`<br>`b=1;` | `while(b==0)`<br>&nbsp;&nbsp;`;`<br>`print(a, b);` |

With all variables initialized to 0, the output has to be 1 and NOT 0. This will further check the write propagation and write atomicity capabilities of your DSM system for sequential consistency. It is a good idea to introduce delays at various points in the execution (put in some idle loops) to ensure that in ALL executions, it only prints out 1.

### Application 2: Merge Sort

This program is intended to stress your DSM implementation. The input data, though shared in your DSM system, is logically partitioned amongst the participating threads. Each thread first sorts its portion of the input. Subsequently, there are several stages of merge - in each stage, one half of the threads fall out and the other half merges its portion of the sorted data with the data of another. Assume that the number of threads participating in the beginning is a power of 2.

Command line:

```text
./a.out <process-num> <total_number_of_Processes>
```

### Application 3: MR Word Count

This toy example uses pthreads for implementing word count and runs on a single machine. Based on this toy example, you need to write a a program to make it work on your DSM system where the threads across machines will cooperate to calculate the word count. Remember you will also need to implement a barrier functionality for your map/reduce functions.

Compiling and running:

```text
> g++ -pthread map_reduce.cpp
>./a.out
```

The test programs are given in the test folder of this application. In addition to these cases we may test your program on additional inputs.

### Application 4: K-means Program

Similar to the above word count example, you need to write a MR-based K-means program. The test inputs are provided in the corresponding folder, but we will use additional inputs to test your code.

---

## Additional Information

* Ricart Agrawala Algorithm ([https://dl.acm.org/citation.cfm?id=358537](https://dl.acm.org/citation.cfm?id=358537))
* MSI protocol ([https://en.wikipedia.org/wiki/MSI_protocol](https://en.wikipedia.org/wiki/MSI_protocol))
* gRPC Programs ([https://grpc.io/docs/languages/cpp/quickstart/](https://grpc.io/docs/languages/cpp/quickstart/))
* Signal handling in Linux ([https://man7.org/linux/man-pages/man7/signal.7.html](https://man7.org/linux/man-pages/man7/signal.7.html))
* Word count material ([https://www.geeksforgeeks.org/how-to-execute-wordcount-program-in-mapreduce-using-cloudera-distribution-hadoop-cdh/](https://www.geeksforgeeks.org/how-to-execute-wordcount-program-in-mapreduce-using-cloudera-distribution-hadoop-cdh/))
* Please note that you can refer to other materials in addition to these links. But make sure you are not violating AI rules.

**gRPC related Information:**

The names of the nodes are to be placed in a file "node_list.txt". This contains the names of the nodes participating in the program in every line. All machines except the last one are Client nodes and last line contains the server name.

We use a customized gRPC version which sits in /home/other/CSE511-26/. We provide a toy Makefile under seq-consistency/example1 for finding the grpc dependency, but it requires further edits to be fully workable. You should modify or make your own Makefile which includes all gRPC related compilation stuff. Note that the project has to be implemented in c/c++ 17 since gRPC has removed support for older C++ versions.
