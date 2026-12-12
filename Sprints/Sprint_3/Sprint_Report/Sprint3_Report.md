# Sprint 3 Report (11/8/26 - 12/5/26)

## Videos
- YouTube [35min Demo](https://www.youtube.com/watch?v=tlXCI-JhW8o) of final project for Client.
- YouTube [15min Demo](https://www.youtube.com/watch?v=EhvjPQnn11E) of final project for class.

## What's New (User Facing)
 * Homeserver Redesign
 * Homeserver Logging
 * Real-Time Messaging
 * Automatic Reconnecting
 * Key Exchange
 * Encrypted Outgoing Messages
 * Sign-in Screen Redesign

## Work Summary (Developer Facing)
We had three main objectives for this sprint. First, we gave the homeserver a proper UI that matches the client's theme. Next, we added logging so the homeserver records every action clients take, both in its window and in a log file. Lastly, we created our Q3Crypto library and used it to build the PQXDH key exchange. Clients now upload their keys when they register, fetch another user's keys to start a chat, and encrypt outgoing messages with the shared key. On the homeserver, we added routes and database tables for storing keys and handing out one-time prekeys safely. We also added live messaging over WebSockets, so messages appear without refreshing. A heartbeat and automatic retries reconnect the client if the connection drops. Finally, the homeserver now checks the session token when a message is posted, and the client returns to the sign-in screen if its token is rejected.

## Unfinished Work
N/A

## Completed Issues/User Stories
Here are links to the issues that we completed in this sprint:

 * [Implement Key Generation](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/30)
 * [Implement Digital Signature](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/31)
 * [Implement Signature Verification](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/32)
 * [Implement Public Key Upload (POST)](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/33)
 * [Implement Public Key Retrieval (GET)](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/34)
 * [Fix post-login flicker and add network request timeouts](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/35)
 * [Implement heartbeat to detect dead connections](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/39)
 * [Store users' keys in the database](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/40)
 * [Save a user's keys and hand out one-time keys safely](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/41)
 * [Let clients upload and fetch keys through the server](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/42)
 * [Implement session key generation for the key exchange](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/43)
 * [Connect the key exchange to the server](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/44)
 * [Prototype live messaging between the homeserver and client](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/45)
 * [Restyle the homeserver window to match the client theme](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/46)
 * [Log homeserver actions to the window and a log file](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/47)
 * [Retry stuck live connection attempts](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/49)
 * [Move crypto code into its own library](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/50)
 * [Upload keys when a user registers](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/51)
 * [Send and receive the initial key exchange message](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/52)
 * [Convert keys to and from JSON](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/53)
 * [Test the key JSON conversion](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/54)
 * [Check the auth token and sender when posting events](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/56)
 * [Send the user back to sign-in when their session token is rejected](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/57)
 * [Bundle the sign-in title font with the client](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/issues/58)
 
 ## Incomplete Issues/User Stories
N/A

## Code Files for Review
Please review the following code files, which were actively developed during this sprint, for quality:
 * [Homeserver](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/tree/Encryption/Code/homeserver)
 * [Client](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/tree/Encryption/Code/Q3_Client)
 * [Q3Crypto Library](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/tree/Encryption/Code/Q3Crypto)
 * [Key JSON Conversion and Tests](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/tree/feat/key-json/Code/Q3_Client)
 * [Event Authentication and Sign-in Fixes](https://github.com/JamesRtoP/26-FA26-SP27-SADSL-CYBER/tree/feat/events-auth/Code)
   
## Retrospective Summary
Here's what went well:
  * Good division of labor
  * Effective work without client meetings
  * Team showed strong progress towards closing GitHub issues.
 
Here's what we'd like to improve:
   * Client Meeting attendance
   * Team communication
  
Here are changes we plan to implement in the next sprint:
   * Team will ask for more feedback from client.
   * Team will use Kanban more effectively.
   * Team will create issues sooner than later.
