Stream server for ESPHome
=========================

Custom component for ESPHome to expose a UART stream over WiFi or Ethernet. Provides a serial-to-wifi bridge as known
from ESPLink or ser2net, using ESPHome.

This component creates a TCP server listening on port 6638 (by default), and relays all data between the connected
clients and the serial port. It doesn't support any control sequences, telnet options or RFC 2217, just raw data.

Usage
-----

Requires ESPHome v2022.3.0 or newer.

```yaml
external_components:
  - source: github://oxan/esphome-stream-server

stream_server:
```

You can set the UART ID and port to be used under the `stream_server` component.

```yaml
uart:
   id: uart_bus
   # add further configuration for the UART here

stream_server:
   uart_id: uart_bus
   port: 1234
```

Sensors
-------
The server provides a binary sensor that signals whether there currently is a client connected:

```yaml
binary_sensor:
  - platform: stream_server
    connected:
      name: Connected
```

It also provides a numeric sensor that indicates the number of connected clients:

```yaml
sensor:
  - platform: stream_server
    connection_count:
      name: Number of connections
```

Advanced
--------
It is possible to define multiple stream servers for multiple UARTs simultaneously:

```yaml
uart:
  - id: uart1
    # ...
  - id: uart2
    # ...

stream_server:
  - uart_id: uart1
    port: 1234
  - uart_id: uart2
    port: 1235
```

The stream server has an internal buffer into which UART data is read before it is transmitted over TCP. The size of
this buffer can be changed using the `buffer_size` option, and must be a power of two. Increasing the buffer size above
the default of 128 bytes can help to achieve optimal throughput, and is especially helpful when using high baudrates. It
can also be necessary to increase the [`rx_buffer_size`][uart-config] option of the UART itself.

```yaml
stream_server:
    buffer_size: 2048
```

[uart-config]: https://esphome.io/components/uart.html#configuration-variables

Access control
--------------
By default the server listens on all local addresses and accepts connections from any client. Two optional
settings can restrict this, for example when the serial port should only be reachable through a VPN such as
WireGuard:

* `bind_address`: local IPv4 address to listen on. When set, the port is only reachable through the network
  interface that has this address, for example the address of a WireGuard interface. If the address cannot be
  bound, the component is marked as failed and logs an error.
* `allowed_clients`: list of client IPv4 addresses that may connect. Connections from any other address are
  closed immediately and a warning is logged. An empty list (the default) allows every client.

Both options are IPv4 only, and omitting them keeps the previous behaviour.

```yaml
stream_server:
  port: 6638
  # Only listen on this device's WireGuard address
  bind_address: 192.0.2.2
  # Only accept the WireGuard peer
  allowed_clients:
    - 192.0.2.1
```

Note that `allowed_clients` checks the source address of the TCP connection, which can be spoofed on a network
the attacker controls. It is a convenience restriction, not authentication. Use it together with `bind_address`
and an encrypted tunnel if the serial port must not be exposed.
