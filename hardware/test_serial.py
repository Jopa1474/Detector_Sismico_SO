
import serial
import struct
import time

PORT = "/dev/ttyUSB0"
BAUD = 115200
TEST_DURATION = 8


def main():
    valid = 0
    invalid = 0
    sequence_gaps = 0
    last_sequence = None
    buffer = bytearray()

    print(f"Conectando a {PORT} a {BAUD} baudios...")

    try:
        with serial.Serial(PORT, BAUD, timeout=0.2) as ser:
            # Abrir el puerto puede reiniciar el Arduino.
            time.sleep(2)
            ser.reset_input_buffer()

            print("Leyendo paquetes binarios...\n")

            start = time.monotonic()
            shown = 0

            while time.monotonic() - start < TEST_DURATION:
                data = ser.read(128)

                if data:
                    buffer.extend(data)

                while True:
                    # Buscar cabecera A5 5A.
                    try:
                        pos = buffer.index(b"\xA5\x5A")
                    except ValueError:
                        # Conservar A5 por si es el inicio
                        # de una cabecera dividida entre lecturas.
                        if buffer[-1:] == b"\xA5":
                            buffer[:] = b"\xA5"
                        else:
                            buffer.clear()
                        break

                    if pos:
                        del buffer[:pos]

                    if len(buffer) < 10:
                        break

                    packet = buffer[:10]

                    # XOR de SEQ y los seis bytes de aceleración.
                    checksum = 0
                    for byte in packet[2:9]:
                        checksum ^= byte

                    if checksum != packet[9]:
                        invalid += 1
                        del buffer[0]
                        continue

                    sequence = packet[2]
                    ax, ay, az = struct.unpack("<hhh", packet[3:9])

                    if last_sequence is not None:
                        expected = (last_sequence + 1) & 0xFF
                        if sequence != expected:
                            sequence_gaps += 1

                    last_sequence = sequence
                    valid += 1

                    if shown < 10:
                        print(
                            f"SEQ={sequence:3d} | "
                            f"X={ax:6d} ({ax / 8192:+.4f} g) | "
                            f"Y={ay:6d} ({ay / 8192:+.4f} g) | "
                            f"Z={az:6d} ({az / 8192:+.4f} g)"
                        )
                        shown += 1

                    del buffer[:10]

            elapsed = time.monotonic() - start

            print("\n--- RESULTADOS ---")
            print(f"Tiempo:              {elapsed:.2f} s")
            print(f"Paquetes válidos:    {valid}")
            print(f"Paquetes inválidos:  {invalid}")
            print(f"Saltos de secuencia: {sequence_gaps}")
            print(f"Frecuencia recibida: {valid / elapsed:.2f} muestras/s")

            if valid > 0:
                print("\nSe recibieron muestras válidas.")
            else:
                print("\nNo se recibieron paquetes válidos.")

    except serial.SerialException as exc:
        print(f"Error al acceder al puerto: {exc}")


if __name__ == "__main__":
    main()
