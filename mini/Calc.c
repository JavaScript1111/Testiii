// SPDX-License-Identifier: GPL-2.0-only
// Win32 console application. Build: tcc -o Calc.exe Calc.c
#include <stdio.h>
#include <windows.h>

int main(void)
{
	char line[128];

	printf("Win32 calculator   |   PID %lu\n", GetCurrentProcessId());
	puts("Try 6 * 7 or 12 / 5. Type q to quit.");
	for (;;) {
		double a, b, result;
		char op, extra;

		printf("> ");
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin) || *line == 'q')
			return 0;
		if (sscanf(line, "%lf %c %lf %c", &a, &op, &b, &extra) != 3) {
			puts("Expected: number operator number");
			continue;
		}
		switch (op) {
		case '+':
			result = a + b;
			break;
		case '-':
			result = a - b;
			break;
		case '*':
			result = a * b;
			break;
		case '/':
			if (!b) {
				puts("Cannot divide by zero");
				continue;
			}
			result = a / b;
			break;
		default:
			puts("Operators: + - * /");
			continue;
		}
		printf("= %.10g\n", result);
	}
}
