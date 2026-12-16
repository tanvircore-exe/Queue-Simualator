# Supershop Queue Management System

A console application in C that simulates a single service counter with one first-come, first-served queue.

Course project for CSE207 (Data Structure), Fall 2026.

## Features
- Add customers with auto-generated IDs
- Start and complete service
- Auto-complete service after 2 minutes (checked when the menu loop runs)
- Automatically start the next waiting customer
- View the live queue, daily statistics and service history
- Save and restore data using text files

## Data Structures
- **Queue (linked list):** waiting customers
- **Stack (linked list):** completed service history, newest first

## How to Run
```bash
gcc Project207.c -o queue
./queue
```
On Windows, run `queue.exe` or open the file in Code::Blocks. Screen clearing uses `cls`, so it is designed for Windows.

## Files Created at Runtime
| File | Purpose |
|---|---|
| `customers.txt` | Arrival log |
| `service_history.txt` | Completed services |
| `server_state.txt` | Customer currently being served |
| `daily_report.txt` | Daily summaries |

## Team (Group 4)
- Tanvir Hossain Nahim
- Abdul Mumit Sharker
