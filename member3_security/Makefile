CC = qcc
CFLAGS = -Vgcc_ntox86_64 -Wall -O2 -I../include
LDFLAGS = -Vgcc_ntox86_64

TARGET = ipc_security_broker
SRC = ipc_security_broker.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

clean:
	rm -f $(TARGET)