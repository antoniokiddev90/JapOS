#ifndef TERMIOS_H
#define TERMIOS_H
struct termios {
    unsigned int c_iflag;
    unsigned int c_oflag;
    unsigned int c_cflag;
    unsigned int c_lflag;
    unsigned char c_cc[32];
};
#define ISIG 0x0001
#define ICANON 0x0002
#define ECHO 0x0008
#define TCSANOW 0
int tcgetattr(int fd, struct termios *termios);
int tcsetattr(int fd, int action, const struct termios *termios);
#endif
