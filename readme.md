# LANS - LAN Search

Simple LAN peer-searching libev "service".

Writen re-learn network programming and libev.

Warning: you can't run two instances of LANS on the same network interface (in general - machine) at once - LANS disables multicast loopback, to not read its own messages. 
This can be "fixed" by replacing loopback protection with explicit filtering out messages with address `discoveryfd` is socket bound to (using getsockname or something).

## License

I don't care, see [UNLICENSE](UNLICENSE)
