#!/usr/bin/env python3
"""Execute the linear MMC IR.

This is a test-only, dependency-free CLI replacement for the PyQt simulator.
It accepts one IR file, reads integers for READ from stdin, prints WRITE
values to stdout, and exits non-zero on malformed IR or runtime faults.

The implementation is intentionally strict: undefined labels, duplicate
labels/functions, undefined variables, bad operand shapes, and falling off a
function without RETURN are errors. That makes compiler output failures
visible in the test suite instead of silently producing zeroes.
"""

import argparse
import re
import sys

REL_OPS = {"==", "!=", "<", "<=", ">", ">="}
ARITH_OPS = {"+", "-", "*", "/"}
NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
LABEL_RE = re.compile(r"^[A-Za-z_.][A-Za-z0-9_.]*$")
INT_RE = re.compile(r"^-?[0-9]+$")


class IRError(Exception):
    def __init__(self, message, line=None):
        super().__init__(message)
        self.line = line


def is_name(token):
    return NAME_RE.match(token) is not None


def is_label(token):
    return LABEL_RE.match(token) is not None


def is_operand(token):
    if token.startswith("#"):
        return INT_RE.match(token[1:]) is not None
    if token.startswith("&") or token.startswith("*"):
        return is_name(token[1:])
    return is_name(token)


def operand_name(token):
    """Return the variable named by an operand, or None for #immediates."""
    if token.startswith("#"):
        return None
    if token.startswith("&") or token.startswith("*"):
        return token[1:]
    return token


def parse_operand(token, line):
    if not is_operand(token):
        raise IRError("malformed operand %r" % token, line)
    return token


def check_rhs(rhs, line):
    if len(rhs) == 1:
        parse_operand(rhs[0], line)
    elif len(rhs) == 3 and rhs[1] in ARITH_OPS:
        parse_operand(rhs[0], line)
        parse_operand(rhs[2], line)
    else:
        raise IRError("malformed assignment right-hand side", line)


class Program:
    def __init__(self):
        self.instructions = []
        self.labels = {}
        self.functions = {}
        self.function_symbols = {}
        self.function_order = []
        self.symbol_owner = {}
        self.current_function = None

    def register_symbol(self, function, name, size=4):
        if function is None:
            raise IRError("variable %r outside a function" % name)
        owner = self.symbol_owner.get(name)
        if owner is None or owner == function:
            self.symbol_owner[name] = function
            symbols = self.function_symbols.setdefault(function, {})
            symbols[name] = max(symbols.get(name, 1), size)
            return
        if function == "main":
            old_symbols = self.function_symbols.get(owner)
            old_size = old_symbols.pop(name, 0) if old_symbols is not None else 0
            self.symbol_owner[name] = "main"
            symbols = self.function_symbols.setdefault("main", {})
            symbols[name] = max(symbols.get(name, 1), size, old_size)

    def add_label(self, name, index, line):
        if name in self.labels:
            raise IRError("duplicate label or function %r" % name, line)
        self.labels[name] = index

    def add_instruction(self, instruction):
        self.instructions.append(instruction)
        return len(self.instructions) - 1


def parse(lines):
    program = Program()
    for line_number, raw in enumerate(lines, 1):
        text = raw.strip()
        if not text:
            continue
        tokens = text.split()
        head = tokens[0]

        if head in ("LABEL", "FUNCTION"):
            if len(tokens) != 3 or tokens[2] != ":":
                raise IRError("expected '%s name :'" % head, line_number)
            name = tokens[1]
            if not is_label(name):
                raise IRError("invalid %s name %r" % (head.lower(), name),
                              line_number)
            index = program.add_instruction((head.lower(), name))
            program.add_label(name, index, line_number)
            if head == "FUNCTION":
                if name in program.functions:
                    raise IRError("duplicate function %r" % name, line_number)
                program.functions[name] = index
                program.function_symbols[name] = {}
                program.function_order.append(name)
                program.current_function = name
            continue

        if program.current_function is None:
            raise IRError("instruction outside a function", line_number)
        function = program.current_function

        if head in ("GOTO",):
            if len(tokens) != 2 or not is_label(tokens[1]):
                raise IRError("expected 'GOTO label'", line_number)
            program.add_instruction(("goto", tokens[1], line_number))
            continue

        if head in ("READ", "PARAM"):
            if len(tokens) != 2 or not is_name(tokens[1]):
                raise IRError("expected '%s variable'" % head, line_number)
            program.register_symbol(function, tokens[1])
            program.add_instruction((head.lower(), tokens[1], line_number))
            continue

        if head in ("WRITE", "ARG", "RETURN"):
            if len(tokens) != 2:
                raise IRError("expected '%s operand'" % head, line_number)
            operand = parse_operand(tokens[1], line_number)
            name = operand_name(operand)
            if name is not None:
                program.register_symbol(function, name)
            program.add_instruction((head.lower(), operand, line_number))
            continue

        if head == "DEC":
            if len(tokens) != 3 or not is_name(tokens[1]):
                raise IRError("expected 'DEC name size'", line_number)
            if not INT_RE.match(tokens[2]):
                raise IRError("invalid DEC size %r" % tokens[2], line_number)
            size = int(tokens[2])
            if size < 0 or size % 4 != 0:
                raise IRError("DEC size must be a non-negative multiple of 4",
                              line_number)
            program.register_symbol(function, tokens[1], size)
            program.add_instruction(("dec", tokens[1], size, line_number))
            continue

        if head == "IF":
            if (len(tokens) != 6 or tokens[4] != "GOTO" or
                    tokens[2] not in REL_OPS):
                raise IRError("expected 'IF x relop y GOTO label'",
                              line_number)
            lhs = parse_operand(tokens[1], line_number)
            rhs = parse_operand(tokens[3], line_number)
            if not is_label(tokens[5]):
                raise IRError("invalid label %r" % tokens[5], line_number)
            for operand in (lhs, rhs):
                name = operand_name(operand)
                if name is not None:
                    program.register_symbol(function, name)
            program.add_instruction(
                ("if", lhs, tokens[2], rhs, tokens[5], line_number))
            continue

        if len(tokens) < 3 or tokens[1] != ":=":
            raise IRError("malformed instruction", line_number)
        lhs = tokens[0]
        if not (is_name(lhs) or (lhs.startswith("*") and is_name(lhs[1:]))):
            raise IRError("invalid assignment target %r" % lhs, line_number)
        if lhs.startswith("*"):
            program.register_symbol(function, lhs[1:])
        else:
            program.register_symbol(function, lhs)

        rhs = tokens[2:]

        if len(rhs) == 2 and rhs[0] == "CALL":
            if not is_name(rhs[1]):
                raise IRError("invalid callee %r" % rhs[1], line_number)
            if lhs.startswith("*"):
                raise IRError("CALL result must be a variable", line_number)
            program.add_instruction(
                ("call", lhs, rhs[1], line_number))
            continue

        check_rhs(rhs, line_number)
        for token in rhs:
            if token in ARITH_OPS:
                continue
            name = operand_name(token)
            if name is not None:
                program.register_symbol(function, name)

        program.add_instruction(("assign", lhs, rhs, line_number))

    if not program.functions:
        raise IRError("no FUNCTION in input")
    if "main" not in program.functions:
        raise IRError("no FUNCTION main")
    return program


class Interpreter:
    def __init__(self, program, stdin_values=None, limit=1_000_000):
        self.program = program
        self.instructions = program.instructions
        self.symbols = {}
        self.memory = {}
        self.next_addr = 0
        self.args = []
        self.calls = []
        self.input = list(stdin_values or [])
        self.output = []
        self.limit = limit
        self.main = program.functions["main"]
        self.allocate(program.function_symbols["main"])

    def allocate(self, symbols):
        saved = {}
        for name, size in symbols.items():
            saved[name] = self.symbols.get(name)
            self.symbols[name] = (self.next_addr, size)
            self.next_addr += size
        return saved

    def restore(self, saved):
        for name, old in saved.items():
            if old is None:
                self.symbols.pop(name, None)
            else:
                self.symbols[name] = old

    def address(self, name, line):
        entry = self.symbols.get(name)
        if entry is None:
            raise IRError("undefined variable %r" % name, line)
        return entry[0]

    def load(self, address, line):
        if address < 0 or address % 4 != 0:
            raise IRError("invalid memory address %d" % address, line)
        return self.memory.get(address // 4, 0)

    def store(self, address, value, line):
        if address < 0 or address % 4 != 0:
            raise IRError("invalid memory address %d" % address, line)
        self.memory[address // 4] = int(value)

    def value(self, operand, line):
        if operand.startswith("#"):
            return int(operand[1:])
        if operand.startswith("&"):
            return self.address(operand[1:], line)
        if operand.startswith("*"):
            address = self.load(self.address(operand[1:], line), line)
            return self.load(address, line)
        return self.load(self.address(operand, line), line)

    def run(self):
        pc = self.main
        steps = 0
        while True:
            if pc < 0 or pc >= len(self.instructions):
                raise IRError("fell off the end of the program")
            instruction = self.instructions[pc]
            op = instruction[0]
            steps += 1
            if steps > self.limit:
                raise IRError("instruction limit exceeded")
            next_pc = pc + 1

            if op in ("label", "function", "dec"):
                pass
            elif op == "goto":
                label = instruction[1]
                if label not in self.program.labels:
                    raise IRError("undefined label %r" % label, instruction[2])
                next_pc = self.program.labels[label]
            elif op == "if":
                _, lhs, relation, rhs, label, line = instruction
                left = self.value(lhs, line)
                right = self.value(rhs, line)
                if relation == "==":
                    taken = left == right
                elif relation == "!=":
                    taken = left != right
                elif relation == "<":
                    taken = left < right
                elif relation == "<=":
                    taken = left <= right
                elif relation == ">":
                    taken = left > right
                else:
                    taken = left >= right
                if taken:
                    if label not in self.program.labels:
                        raise IRError("undefined label %r" % label, line)
                    next_pc = self.program.labels[label]
            elif op == "read":
                if not self.input:
                    raise IRError("READ with no input", instruction[2])
                value = self.input.pop(0)
                self.store(self.address(instruction[1], instruction[2]),
                           value, instruction[2])
            elif op == "write":
                self.output.append(self.value(instruction[1], instruction[2]))
            elif op == "return":
                value = self.value(instruction[1], instruction[2])
                if not self.calls:
                    return value
                return_ip, result, saved, saved_next = self.calls.pop()
                self.restore(saved)
                self.next_addr = saved_next
                self.store(self.address(result, instruction[2]), value,
                           instruction[2])
                next_pc = return_ip
            elif op == "arg":
                self.args.append(self.value(instruction[1], instruction[2]))
            elif op == "param":
                if not self.args:
                    raise IRError("PARAM without ARG", instruction[2])
                value = self.args.pop()
                self.store(self.address(instruction[1], instruction[2]),
                           value, instruction[2])
            elif op == "call":
                _, result, callee, line = instruction
                if callee not in self.program.functions:
                    raise IRError("undefined function %r" % callee, line)
                if result not in self.symbols:
                    raise IRError("undefined result variable %r" % result, line)
                saved = self.allocate(self.program.function_symbols[callee])
                self.calls.append((next_pc, result, saved, self.next_addr))
                next_pc = self.program.functions[callee]
            elif op == "assign":
                _, lhs, rhs, line = instruction
                if len(rhs) == 1:
                    value = self.value(rhs[0], line)
                else:
                    left = self.value(rhs[0], line)
                    right = self.value(rhs[2], line)
                    if rhs[1] == "+":
                        value = left + right
                    elif rhs[1] == "-":
                        value = left - right
                    elif rhs[1] == "*":
                        value = left * right
                    else:
                        if right == 0:
                            raise IRError("division by zero", line)
                        value = left // right
                if lhs.startswith("*"):
                    self.store(self.load(self.address(lhs[1:], line), line),
                               value, line)
                else:
                    self.store(self.address(lhs, line), value, line)
            else:
                raise IRError("unknown instruction %r" % (op,), instruction[-1])

            pc = next_pc


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ir", help="MMC IR file")
    parser.add_argument("--stdin", help="file containing READ integers")
    args = parser.parse_args(argv)

    try:
        with open(args.ir, "r", encoding="utf-8") as source:
            lines = source.readlines()
        program = parse(lines)
        values = []
        if args.stdin:
            with open(args.stdin, "r", encoding="utf-8") as source:
                values = [int(token) for token in source.read().split()]
        elif not sys.stdin.isatty():
            values = [int(token) for token in sys.stdin.read().split()]
        interpreter = Interpreter(program, values)
        interpreter.run()
        for value in interpreter.output:
            print(value)
    except IRError as error:
        location = "" if error.line is None else ":%d" % error.line
        sys.stderr.write("irsim%s: %s\n" % (location, error))
        return 1
    except (OSError, ValueError) as error:
        sys.stderr.write("irsim: %s\n" % error)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
