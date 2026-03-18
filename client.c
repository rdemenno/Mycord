#include <stdbool.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <ctype.h>
#include <stdint.h>

// Enum for each type of message that can be recieved or sent
typedef enum MessageType {
    LOGIN = 0,
    LOGOUT = 1,
    MESSAGE_SEND = 2,
    MESSAGE_RECV = 10,
    DISCONNECT = 12,
    SYSTEM = 13
} message_type_t;

// Packed struct that holds all information to be sent to the server or recieved by the client
typedef struct __attribute__((packed)) Message {
    unsigned int type; // The type of message
    unsigned int time; // Timestamp of when the message was sent
    char username[32]; // Name of the user who sent the message
    char message[1024]; // The message
} message_t;


typedef struct Settings {
    struct sockaddr_in server;
    bool quiet;
    int socket_fd;
    bool running;
    char username[32];
} settings_t;

static char* COLOR_RED = "\033[31m";
static char* COLOR_GRAY = "\033[90m";
static char* COLOR_RESET = "\033[0m";
static settings_t settings = {0};
static pthread_t main_thread; // Need a way to interrupt getline() in main when a disconnect is received, so we'll store it's thread in this variable

/*
Prints an error message to stderr
@param error_message: The error message to print
*/
void print_error(const char* error_message) {
    fprintf(stderr, "Error: %s\n", error_message);
}

/*
Parses and outputs messages to stdout with the corresponding formatting for the message type. For MESSAGE_RECV types, will also highlight username in red and play the \a sound(if --quiet not specified) as well as print "@" before any mentions. Adapted from Highlighter assignment
@param server_msg: Pointer to the message struct to be processed
@param line: Pointer to the actual message text to be processed
@return: 1 on success, -1 on failure
*/
int parse_line(message_t* server_msg, char* line) {

    // Process MESSAGE_RECV types and format any user mentions
    if (server_msg->type == MESSAGE_RECV) {

        // Only print timestamp and user if this is not a recursive call. If it is a recursive call, line will be at a larger address than server_msg->message
        if (line == server_msg->message) {
            char buffer[80];

            // Convert the unix epoch time to struct tm for formatting purposes
            time_t rawtime = (time_t) server_msg->time;
            struct tm *timeinfo;
            timeinfo = localtime(&rawtime);

            strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", timeinfo); // Put the newly formatted time into the buffer
            printf("[%s] %s: ", buffer, server_msg->username); // Print the data that preceeds the message
        }

        char* found_search_text_location = strstr(line, settings.username); // Get the location of the first matching instance of the search text (username) in the line
        int search_text_length = strlen(settings.username); // Hold the length of the search text (username)
        int count = 0; // Counter for the amount of times search text was found in the line

        // Check if the search text (username) was found, if so process the line for highlighting and prefix
        if (found_search_text_location) {
            count++; // Increment the counter
            int len = found_search_text_location - line; // Get the length of the text before the search text
            fwrite(line, sizeof(char), len, stdout); // Write the text preceeding the search text to the output

            // If a color was requested, highlight and write the search text and then reset the color. Also outputs the prefix
            if (!settings.quiet) {
                fprintf(stdout, "\a%s@%s%s",  COLOR_RED, settings.username, COLOR_RESET);
            }

            // If the user requested no color, just write the prefix and search text with no highlighting
            else {
                fprintf(stdout, "@%s", settings.username);
            }
            count += parse_line(server_msg, found_search_text_location + search_text_length); // Parse the remaining portion of the line to check for more instances of search text. Increment the counter by the amount found
        }

        // If the search text was not found, just write the line without alterations
        else {
            fprintf(stdout, "%s\n", line);
        }
        return 1;
    }

    // Print SYSTEM type messages in all gray
    else if (server_msg->type == SYSTEM) {
        printf("%s[%s] %s%s\n", COLOR_GRAY,server_msg->username, server_msg->message, COLOR_RESET);
        return 1;
    }

    // Print DISCONNECT type messages in all red. Kill the main thread to gracefully exit
    else if (server_msg->type == DISCONNECT) {
        printf("%s[DISCONNECT] %s%s\n", COLOR_RED,server_msg->message, COLOR_RESET);
        settings.running = false;
        pthread_kill(main_thread, SIGUSR1); // Interrupt the getline() blocking call in main
        return 1;
    }

    // Message type doesn't match any of the recieved message types
    else {
        print_error("Unknown message type");
        return -1;
    }
}

// Prints the help menu
void print_help() {
    printf("usage: ./client [-h] [--port PORT] [--ip IP] [--domain DOMAIN] [--quiet]\n\n");
    printf("mycord client\n\n");
    printf("options:\n");
    printf("  --help                show this help message and exit\n");
    printf("  --port PORT           port to connect to (default: 8080)\n");
    printf("  --ip IP               IP to connect to (default: \"127.0.0.1\")\n");
    printf("  --domain DOMAIN       Domain name to connect to (if domain is specified, IP must not be)\n");
    printf("  --quiet               do not perform alerts or mention highlighting\n\n");
    printf("examples:\n");
    printf("  ./client --help (prints the above message)\n");
    printf("  ./client --port 1738 (connects to a mycord server at 127.0.0.1:1738)\n");
    printf("  ./client --domain example.com (connects to a mycord server at example.com:8080)\n");
}

/*
Sets defaults and processes any provided arguments, placing them in the settings struct
@param argc: The number of arguments provided
@param argv: Pointer to array of arguments
@return 1 on success, -1 on failure, -2 if --help specified
*/
int process_args(int argc, char *argv[]) {
    
    // Initialize defaults
    settings.server.sin_port = htons(8080);
    settings.server.sin_family = AF_INET;
    if (inet_pton(AF_INET, "127.0.0.1", &(settings.server.sin_addr)) == -1) {
        print_error("Failed to set default IP address");
        return -1;
    }
    settings.quiet = false;
    settings.running = false;

    bool ip_specified = false; // Keeps track of if the user defines an ip address. We will check this value when --domain is used to avoid conflicts
    bool domain_specified = false; // Keeps track of if the user defines a domain. We will check this value when --ip is used to avoid conflicts
    
    // Iterate through all arguments
    for (int i = 1; i < argc; i++) {

        // Checks for help argument
        if (strcmp(argv[i], "--help") == 0) {
            print_help(); // Print the help menu and return -2 to exit
            return -2;
        }

        // If --port is specified, update the sin_port field
        else if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 < argc) {
                int port = atoi(argv[i + 1]);

                // Check that port is valid. If it is, update sin_port with the network byte order of the port
                if (port > 1023 && port <= 65535) {
                    settings.server.sin_port = htons(port);
                }
                else {
                    print_error("Invalid port argument");
                    return -1;
                }
                i++;
            }
            else {
                print_error("No port number following --port flag");
                return -1;
            }
        }

        // If --ip is specified, update sin_addr
        else if (strcmp(argv[i], "--ip") == 0) {

            // Both domain and ip cannot be specified
            if (domain_specified) {
                print_error("--ip cannot be specified when --domain is also specified");
                return -1;
            }
            if (i + 1 < argc) {

                // Put the adress into sin_addr in network byte order
                if (inet_pton(AF_INET, argv[i + 1], &(settings.server.sin_addr)) == -1) {
                    print_error("Failed to set specified IP address");
                    return -1;
                }
                i++;
                ip_specified = true; // Check this value when --domain is specified to avoid conflicts
            }
            else {
                print_error("No IP address following --ip flag");
                return -1;
            }
        }

        // If --domain specified, resolve host name and update sin_addr
        else if (strcmp(argv[i], "--domain") == 0) {

            // Both domain and ip cannot be specified
            if (ip_specified) {
                print_error("--domain cannot be specified when --ip is also specified");
                return -1;
            }
            if (i + 1 < argc) {
                struct hostent* host_info = gethostbyname(argv[i + 1]); // Retrieve addresses for the host name
                if (host_info == NULL) {
                    print_error("Failed to resolve host name");
                    return -1;
                }
                if (host_info->h_addrtype != AF_INET) {
                    print_error("Address type is not AF_INET");
                    return -1;
                }
                if (host_info->h_addr_list[0] == NULL) {
                    print_error("No IPv4 addresses found");
                    return -1;
                }

                settings.server.sin_addr = *(struct in_addr*)host_info->h_addr_list[0]; // Use the first Ipv4 address for sin_addr               
                i++;
                domain_specified = true;
            }
            else {
                print_error("No domain name following --domain flag");
                return -1;
            }
        }

        // If --quiet specified, change settings to avoid highlighting/notifications
        else if (strcmp(argv[i], "--quiet") == 0) {
            settings.quiet = true;
        }

    }
    return 1;
}

/*
Uses the whoami command to get the name of the user and copy it to settings.username
@return 1 on success, -1 on failure
*/
int get_username() {
    FILE* fp;
    char buffer[32]; // Buffer to hold the username

    fp = popen("whoami", "r"); // Perform the whoami command
    if (fp == NULL) {
        print_error("Failed to retrieve username");
        pclose(fp);
        return -1;
    }

    char* result = fgets(buffer, 32, fp); // Place the username into the buffer
    if (result == NULL) {
        print_error("Failed to read username");
        pclose(fp);
        return -1;
    }

    int len = strlen(buffer);
    if (len == 0) {
        print_error("Username is empty");
        pclose(fp);
        return -1;
    }

    // Iterate through all chars in the username
    for (int i = 0; i < len; i++) {

        // Replace the trailing new line from whoami with a null terminator instead. Adjust len to exlude the altered character
        if (buffer[i] == 10) {
            buffer[i] = 0;
            len--;
            continue;
        }

        // Check that all characters are printable
        if (buffer[i] < 32 || buffer[i] > 126) {
            print_error("Username is not printable");
            pclose(fp);
            return -1;
        }
    }
    strncpy(settings.username, buffer, 32); // Copy the username in the buffer to settings.username
    pclose(fp);
    return 1;
}

/*
Sends logout message and sets settings.running to false
@return 1 on success
*/
int logout(void) {

    // Create a logout message with only the network byte order message type specified
    message_t logout_msg;
    logout_msg.type = htonl(LOGOUT);
    logout_msg.time = 0;
    strncpy(logout_msg.username, "", 32);
    strncpy(logout_msg.message, "", 1024);

    ssize_t bytes_written = write(settings.socket_fd, &logout_msg, sizeof(logout_msg)); // Attempt to send the logout message
    if (bytes_written <= 0) {
        print_error("Failed to send logout");
    }
    settings.running = false; // After logout, set setttings.running to false to end other threads
    return 1;
}

/*
Handle SIGINT and SIGTERM by logging out and returning
@param signal: the signal to be handled
*/
void handle_signal(int signal) {
    logout();
    return;
}

/*
Only exists to interrupt the getline() blocking call in main and return
@param signal: SIGUSR1 to be handled
*/ 
void handle_sigusr1(int signal) {
    return;
}

/*
Thread to continuously check for incoming messages and process them
*/
void* receive_messages_thread(void* arg) {

    // Only check for messages while the connection is open
    while (settings.running) {
        message_t server_msg;
        size_t total_bytes = 0;
        size_t expected_bytes = sizeof(server_msg);

        // Attempt to read message from the server. Ensure we get a full read
        while(total_bytes < expected_bytes) {
            ssize_t bytes_read = read(settings.socket_fd, (char*)&server_msg + total_bytes, expected_bytes - total_bytes);

            // The connection was closed
            if (bytes_read == 0) {
                settings.running = false;
                break;
            }

            else if (bytes_read < 0) {
                if (errno != EINTR && settings.running) {
                    print_error("Failed to read message from server");
                }
                break;
            }
            total_bytes += bytes_read;
        }

        // If we read the full message, process it and output to stdout
        if (total_bytes == expected_bytes) {
            server_msg.type = ntohl(server_msg.type); // Convert type and time to host byte order
            server_msg.time = ntohl(server_msg.time);
            parse_line(&server_msg, server_msg.message); // Parse the messages and print them to stdout
        }
    }
    return NULL;
}

int main(int argc, char *argv[]) {

    // Setup sigactions for SIGINT and SIGTERM
    struct sigaction new_action, old_action;
    new_action.sa_handler = handle_signal;
    sigaction(SIGINT, &new_action, &old_action);
    sigaction(SIGTERM, &new_action, &old_action);

    main_thread = pthread_self(); // Store the main thread ID

    // Send SIGUSR1 to an empty handler when DISCONNECT message is recieved. This ensures that getline() stops blocking and the process terminates gracefully
    struct sigaction usr1_action;
    usr1_action.sa_handler = handle_sigusr1;
    sigaction(SIGUSR1, &usr1_action, NULL);


    int result = process_args(argc, argv); // Attempt to process the arguments

    // Help menu was printed, so exit
    if (result == -2) {
        return 0;
    }
    if (result == -1) {
        print_error("Failed to parse arguments");
        return -1;
    }
    get_username(); // Retrieve the username and place it in settings.username
    
    // Create ipv4 socket
    settings.socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (settings.socket_fd == -1) {
        print_error("Error on socket creation");
        return -1;
    }

    // Connect to the server
    if (connect(settings.socket_fd, (const struct sockaddr*)&settings.server, sizeof(settings.server)) == -1) {
        print_error("Connection failed");
        return -1;
    }

    // create and send login message with only message type and username populated.
    message_t login_msg;
    login_msg.type = htonl(LOGIN); // Use network byte order
    login_msg.time = 0;
    strncpy(login_msg.message, "", 1024);
    strncpy(login_msg.username, settings.username, 32);
    
    // Attempt to send login message
    if (write(settings.socket_fd, &login_msg, sizeof(login_msg)) <= 0) {
        print_error("Failed to send login request");
        close(settings.socket_fd);
        return -1;
    }
    settings.running = true; // Communication has been established, set runnning to true

    // Create and start receive messages thread
    pthread_t t1;
    pthread_create(&t1, NULL, receive_messages_thread, NULL);

    // Read stdin lines and send messages while the socket is open
    while (settings.running) {
        char* line = NULL;
        size_t len = 0;
        ssize_t read;
        bool validated = true; // Keeps track of any failure in validating the message
        int msg_len = -1;
        read = getline(&line, &len, stdin); // Read stdin line

        // Logout on EOF
        if (read == -1) {
            logout();
            validated = false;
        }
        msg_len = strlen(line);

        // Check if message is too long. Use 1024 instead of 1023 and 2 instead of 1 since the new line character hasn't been removed yet
        if (validated && (msg_len < 2 || msg_len > 1024)) {
            print_error("Message is too long or empty");
            validated = false;
        }
        
        // Check for nonprintable characters and remove new line character
        if (validated) {
            
            // Iterate through all characters
            for (int i = 0; i < msg_len; i++) {

                // Replace the trailing new line from whoami with a null terminator instead. Adjust len to exlude the altered character
                if (line[i] == 10) {
                    line[i] = 0;
                    msg_len--;
                    continue;
                }

                // Check if the current character is printable
                if (line[i] < 32 || line[i] > 126) {
                    print_error("Message contains non-printable character(s)");
                    validated = false;
                    break;
                }
            }
        }

        // Free the line pointer and continue if the message was invalid
        if (!validated) {
            if (line) {
                free(line);
            }
            continue;
        }

        // Populate the message struct with the message type and message content
        message_t send_msg;
        send_msg.type = htonl(MESSAGE_SEND); // Convert to network byte order
        send_msg.time = 0;
        strncpy(send_msg.username, "", 32);
        strncpy(send_msg.message, line, 1024);

        ssize_t bytes_written = write(settings.socket_fd, &send_msg, sizeof(send_msg)); // Attempt to send the message
        if (bytes_written <= 0) {
            print_error("Failed to send message");
        }
        else {
            usleep(260000); // Sleep for 0.26 seconds to prevent more than 5 messages being sent within 1 second
        }
        if (line) {
            free(line); // Free the line pointer
        }
    }
    
    // wait for the thread / clean up
    void* ret;
    pthread_join(t1, &ret);

    // cleanup and return
    close(settings.socket_fd);
    settings.socket_fd = -1;
    return 0;
}
