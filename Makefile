CC      = gcc
BASE    = -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra
SAN     = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
CFLAGS  = $(BASE) $(SAN)
AM  = abs_machine.c
SUB = subscribers.c idx1_name.c
COM = communications.c idx2_num.c
ALL = database.c $(AM) $(SUB) $(COM)
TESTS = test_communications test_subscribers test_database test_idx1_name

test: $(TESTS)
	for t in $(TESTS); do ./$$t || exit 1; done

# same tests without sanitizers
plain:
	$(MAKE) clean
	$(MAKE) test SAN=-O2

# Linux / GNU ld only
crashtest: test_crash.c $(ALL)
	$(CC) $(CFLAGS) -Wl,--wrap=WriteBlock,--wrap=FreeBlock $^ -o test_crash
	./test_crash
	$(CC) $(CFLAGS) -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc test_faults.c $(ALL) -o test_faults
	./test_faults

test_communications: test_communications.c $(AM) $(COM)
	$(CC) $(CFLAGS) $^ -o $@
test_subscribers: test_subscribers.c $(AM) $(SUB)
	$(CC) $(CFLAGS) $^ -o $@
test_database: test_database.c $(ALL)
	$(CC) $(CFLAGS) $^ -o $@
stress_names: stress_names.c idx1_name.c $(AM)
	$(CC) $(CFLAGS) -DNODE_CAP=340 $^ -o $@

clean:
	rm -f $(TESTS) test_crash test_faults *.dat *.nam *.num *.idx *.com *.cix

.PHONY: test plain crashtest clean
