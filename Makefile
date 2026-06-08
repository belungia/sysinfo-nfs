CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -g -std=c11 \
          -D_GNU_SOURCE -D_DEFAULT_SOURCE \
          -Isrc
LDFLAGS = -lconfig -lpthread

TARGET  = sysinfo_nfs
SRCDIR  = src
SRCS    = $(wildcard $(SRCDIR)/*.c)
OBJS    = $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	rm -rf $(OBJS)

$(SRCDIR)/%.o: $(SRCDIR)/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(SRCDIR)/*.o $(TARGET)
