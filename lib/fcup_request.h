/*
 * Copyright (c) 2022 fduncanh
 * All Rights Reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 */

/* this file is part of raop.c via http_handlers.h and should not be included in any other file */


//produces the fcup request plist in xml format as a null-terminated string
char *create_fcup_request(const char *url, int request_id, const char *client_session_id, int *datalen) {
    char *plist_xml = NULL;
    /* values taken from apsdk-public;  */
    /* these seem to be arbitrary choices */
    const int sessionID = 1;
    const int FCUP_Response_ClientInfo = 1;
    const int FCUP_Response_ClientRef = 40030004;

    /* taken from a working AppleTV? */
    const char User_Agent[] = "AppleCoreMedia/1.0.0.11B554a (Apple TV; U; CPU OS 7_0_4 like Mac OS X; en_us";
    
    plist_t req_root_node = plist_new_dict();
    
    plist_t session_id_node = plist_new_uint((int64_t) sessionID);   
    plist_dict_set_item(req_root_node, "sessionID", session_id_node);
    plist_t type_node = plist_new_string("unhandledURLRequest");
    plist_dict_set_item(req_root_node, "type", type_node);

    plist_t fcup_request_node = plist_new_dict();

    plist_t client_info_node = plist_new_uint(FCUP_Response_ClientInfo);
    plist_dict_set_item(fcup_request_node, "FCUP_Response_ClientInfo", client_info_node);
    plist_t client_ref_node = plist_new_uint((int64_t) FCUP_Response_ClientRef);
    plist_dict_set_item(fcup_request_node, "FCUP_Response_ClientRef", client_ref_node);
    plist_t request_id_node = plist_new_uint((int64_t) request_id);
    plist_dict_set_item(fcup_request_node, "FCUP_Response_RequestID", request_id_node);
    plist_t url_node = plist_new_string(url);
    plist_dict_set_item(fcup_request_node, "FCUP_Response_URL", url_node);
    plist_t session_id1_node = plist_new_uint((int64_t) sessionID);    
    plist_dict_set_item(fcup_request_node, "sessionID", session_id1_node);
				    
    plist_t fcup_response_header_node = plist_new_dict();
    plist_t playback_session_id_node = plist_new_string(client_session_id);       
    plist_dict_set_item(fcup_response_header_node, "X-Playback-Session-Id", playback_session_id_node);
    plist_t user_agent_node = plist_new_string(User_Agent);
    plist_dict_set_item(fcup_response_header_node, "User-Agent", user_agent_node);

    plist_dict_set_item(fcup_request_node, "FCUP_Response_Headers", fcup_response_header_node);
    plist_dict_set_item(req_root_node, "request", fcup_request_node);
    
    uint32_t uint_val = 0;
    
    plist_to_xml(req_root_node, &plist_xml, &uint_val);
    *datalen = (int) uint_val;
    plist_free(req_root_node);
    assert(plist_xml[*datalen] == '\0');
    return plist_xml; //needs to be freed after use
}

static int
reverse_send(raop_t *raop, const char *plist_xml, const char *client_session_id) {
    int requestlen = 0;

    int socket_fd = httpd_get_connection_socket_by_type(raop->httpd, CONNECTION_TYPE_EVENT, 1);
    if (socket_fd < 0) {
        logger_log(raop->logger, LOGGER_ERR, "reverse request: no reverse-HTTP (event) connection");
        return -1;
    }
    logger_log(raop->logger, LOGGER_DEBUG, "reverse_send send socket = %d", socket_fd);
    
    /* use http_response tools for creating the reverse http request */
    http_response_t *request = http_response_create();
    http_response_reverse_request_init(request, "POST", "/event", "HTTP/1.1");
    http_response_add_header(request, "X-Apple-Session-ID", client_session_id);
    http_response_add_header(request, "Content-Type", "text/x-apple-plist+xml");
    http_response_finish(request, plist_xml, (int) strlen(plist_xml));

    const char *http_request = http_response_get_data(request, &requestlen); 
    int send_len = send(socket_fd, http_request, requestlen, 0);
    if (send_len < 0) {
        int sock_err = SOCKET_GET_ERROR();
	logger_log(raop->logger, LOGGER_ERR, "fcup_request: send  error %d:%s\n",
		 sock_err, SOCKET_ERROR_STRING(sock_err));
	http_response_destroy(request);
        /* shut down connection? */
        return -1;
    }

    if (logger_get_level(raop->logger) >= LOGGER_DEBUG) {
        char *request_str =  utils_data_to_text(http_request, requestlen);
        logger_log(raop->logger, LOGGER_DEBUG, "\n%s", request_str);
        free (request_str);
    }
    http_response_destroy(request);
    logger_log(raop->logger, LOGGER_DEBUG,"reverse_request: sent Request of %d bytes from socket %d\n",
               send_len, socket_fd);
    return 0;
}

#define REVERSE_QUEUE_SIZE 32
#define REVERSE_RESPONSE_TIMEOUT_SECS 3

typedef struct reverse_request_s {
    char *plist_xml;
    char *session_id;
} reverse_request_t;

typedef struct reverse_request_queue_s {
    raop_conn_t *conn;
    reverse_request_t queue[REVERSE_QUEUE_SIZE];
    int head;
    int count;
    bool in_flight;
    time_t last_sent_time;
    mutex_handle_t mutex;
} reverse_request_queue_t;

void *fetch_reverse_queue(raop_t *raop) {
    raop_conn_t *conn = (raop_conn_t *) httpd_get_connection_by_type(raop->httpd, CONNECTION_TYPE_EVENT, 1);      
    if (!conn) {
        logger_log(raop->logger, LOGGER_ERR, "no reverse-HTTP (EVENT) connection");
        return NULL;
    }
    if (!conn->reverse_request_queue) {
        logger_log(raop->logger, LOGGER_ERR, "reverse_request_queue does not exist");
        return NULL;
    }      
    return conn->reverse_request_queue;
}
   
static void*
reverse_queue_init(raop_conn_t *conn) {
    reverse_request_queue_t *reverse_queue = calloc(1, sizeof(reverse_request_queue_t));
    assert(reverse_queue);
	   logger_log(conn->raop->logger, LOGGER_DEBUG, "reverse_request_queue created");
    reverse_queue->conn = conn;
    MUTEX_CREATE(reverse_queue->mutex);
    return (void *) reverse_queue;
}

static void
reverse_queue_clear_locked(reverse_request_queue_t *reverse_queue) {
    while (reverse_queue->count) {
        reverse_request_t *r = &reverse_queue->queue[reverse_queue->head];
        free(r->plist_xml);
        free(r->session_id);
        r->plist_xml = NULL;
        r->session_id = NULL;
        reverse_queue->head = (reverse_queue->head + 1) % REVERSE_QUEUE_SIZE;
        reverse_queue->count--;
    }
    reverse_queue->in_flight = false;
}

/* call with reverse_queue_mutex held */
static void
reverse_queue_flush_locked(reverse_request_queue_t *reverse_queue) {
    while (!reverse_queue->in_flight && reverse_queue->count) {
        reverse_request_t r = reverse_queue->queue[reverse_queue->head];
        reverse_queue->queue[reverse_queue->head].plist_xml = NULL;
        reverse_queue->queue[reverse_queue->head].session_id = NULL;
        reverse_queue->head = (reverse_queue->head + 1) % REVERSE_QUEUE_SIZE;
        reverse_queue->count--;
        if (reverse_send(reverse_queue->conn->raop, r.plist_xml, r.session_id) == 0) {
            reverse_queue->in_flight = true;
            reverse_queue->last_sent_time = time(NULL);
        }
        free(r.plist_xml);
        free(r.session_id);
    }
}

static void
reverse_queue_destroy(raop_conn_t *conn) {
    reverse_request_queue_t *reverse_queue = (reverse_request_queue_t *) conn->reverse_request_queue;  
    MUTEX_LOCK(reverse_queue->mutex);
    reverse_queue_clear_locked(reverse_queue);
    MUTEX_UNLOCK(reverse_queue->mutex);
    MUTEX_DESTROY(reverse_queue->mutex);    
    free (reverse_queue);
}
 
static void
reverse_http_response_received(void *conn_opaque) {
    raop_conn_t *conn = (raop_conn_t *) conn_opaque;
    logger_log(conn->raop->logger, LOGGER_DEBUG, "HTTP/1.1 reverse response received");
    reverse_request_queue_t *reverse_queue = (reverse_request_queue_t *) conn->reverse_request_queue;
    if (!reverse_queue) {
        return;
    }
    MUTEX_LOCK(reverse_queue->mutex);
    reverse_queue->in_flight = false;
    reverse_queue_flush_locked(reverse_queue);
    MUTEX_UNLOCK(reverse_queue->mutex);
}

/* queue a reverse request (takes a copy of plist_xml and client_session_id), and send it if possible */
static void
reverse_queue_add(reverse_request_queue_t * reverse_queue, const char *plist_xml, const char *client_session_id) {
    MUTEX_LOCK(reverse_queue->mutex);
    if (reverse_queue->in_flight && time(NULL) - reverse_queue->last_sent_time > REVERSE_RESPONSE_TIMEOUT_SECS) {
        logger_log(reverse_queue->conn->raop->logger, LOGGER_WARNING, "no answer to the previous reverse request: sending the next one");
        reverse_queue->in_flight = false;
    }
    if (reverse_queue->count == REVERSE_QUEUE_SIZE) {
        logger_log(reverse_queue->conn->raop->logger, LOGGER_ERR, "reverse request queue is full: request dropped");
    } else {
        int tail = (reverse_queue->head + reverse_queue->count) % REVERSE_QUEUE_SIZE;
        reverse_queue->queue[tail].plist_xml = strdup(plist_xml);
        reverse_queue->queue[tail].session_id = strdup(client_session_id ? client_session_id : "");
        reverse_queue->count++;
    }
    reverse_queue_flush_locked(reverse_queue);
    MUTEX_UNLOCK(reverse_queue->mutex);
}

int fcup_request(void *conn_opaque, const char *media_url, const char *client_session_id, int request_id) {
    int datalen = 0;
    /* create xml plist request data */
    char *plist_xml = create_fcup_request(media_url, request_id, client_session_id, &datalen);
    assert (conn_opaque); 
    raop_conn_t *conn = (raop_conn_t *) conn_opaque;
    reverse_request_queue_t *reverse_queue = (reverse_request_queue_t *) fetch_reverse_queue(conn->raop);
    if (!reverse_queue) {
        free(plist_xml);
        return -1;
    }
    reverse_queue_add(reverse_queue, plist_xml, client_session_id);
    free(plist_xml);
    return 0;
}

#if 0
/* the reverse channel was closed: forget pending requests */
static void
raop_reverse_reset(raop_conn_t *conn) {
    reverse_request_queue_t *reverse_queue = (reverse_request_queue_t *) fetch_reverse_queue(conn->raop);
    assert(reverse_queue);
    MUTEX_LOCK(reverse_queue->mutex);
    reverse_queue_clear_locked(reverse_queue);
    MUTEX_UNLOCK(reverse_queue->mutex);
}


//enevts should be seenty with protocol EVENT/1.0 are do not get responded to.

/* video state events sent to the client on the reverse channel ("category" = "video") */

static void
    reverse_queue_video_event(raop_t *raop, plist_t event, const char *client_session_id) {
    char *plist_xml = NULL;
    uint32_t len = 0;
    plist_dict_set_item(event, "category", plist_new_string("video"));
    plist_to_xml(event, &plist_xml, &len);
    plist_free(event);
    if (plist_xml) {
        logger_log(raop->logger, LOGGER_DEBUG, "queueing reverse video event:\n%s", plist_xml);
        reverse_request_queue_t *reverse_queue = (reverse_request_queue_t *) fetch_reverse_queue(raop);	
        reverse_queue_add(reverse_queue, plist_xml, client_session_id);
        plist_mem_free(plist_xml);
    }
}

/* {state, sessionID, [reason], [params: {uuid}]} */
static void
reverse_video_state_event(raop_t *raop, const char *state, int event_session_id, const char *item_uuid,
                          const char *reason, const char *client_session_id) {
    plist_t event = plist_new_dict();
    plist_dict_set_item(event, "sessionID", plist_new_uint((uint64_t) event_session_id));
    plist_dict_set_item(event, "state", plist_new_string(state));
    if (reason) {
        plist_dict_set_item(event, "reason", plist_new_string(reason));
    }
    if (item_uuid) {
        plist_t params = plist_new_dict();
        plist_dict_set_item(params, "uuid", plist_new_string(item_uuid));
        plist_dict_set_item(event, "params", params);
    }
    reverse_queue_video_event(raop, event, client_session_id);
}

/* {type, sessionID, [uuid]}: "itemPlayedToEnd", "currentItemChanged" */
static void
reverse_video_typed_event(raop_t *raop, const char *type, int event_session_id, const char *item_uuid,
                          const char *client_session_id) {
    plist_t event = plist_new_dict();
    plist_dict_set_item(event, "sessionID", plist_new_uint((uint64_t) event_session_id));
    plist_dict_set_item(event, "type", plist_new_string(type));
    if (item_uuid) {
        plist_dict_set_item(event, "uuid", plist_new_string(item_uuid));
    }
    reverse_queue_video_event(raop, event, client_session_id);
}

/* "itemRemoved": here sessionID is the X-Apple-Session-ID string, not the integer event session id */
static void
reverse_video_item_removed_event(raop_t *raop, const char *item_uuid, const char *client_session_id) {
    plist_t event = plist_new_dict();
    plist_dict_set_item(event, "sessionID", plist_new_string(client_session_id));
    plist_dict_set_item(event, "type", plist_new_string("itemRemoved"));
    if (item_uuid) {
        plist_dict_set_item(event, "uuid", plist_new_string(item_uuid));
    }
    reverse_queue_video_event(raop, event, client_session_id);
}

/* tell the client that the current HLS item has played to its end (e.g. an advertisement), so it moves
   on to the next item (sequence used by java-airplay, which the YouTube app accepts) */
static void
reverse_video_item_ended(raop_t *raop, int event_session_id, const char *item_uuid, const char *client_session_id) {
    logger_log(raop->logger, LOGGER_INFO, "HLS item %s played to end: sending end-of-item events", item_uuid);
    reverse_video_state_event(raop, "loading", event_session_id, item_uuid, NULL, client_session_id);
    reverse_video_typed_event(raop, "itemPlayedToEnd", event_session_id, item_uuid, client_session_id);
    reverse_video_state_event(raop, "stopped", event_session_id, item_uuid, "ended", client_session_id);
    reverse_video_item_removed_event(raop, item_uuid, client_session_id);
    reverse_video_typed_event(raop, "currentItemChanged", event_session_id, NULL, client_session_id);
    reverse_video_state_event(raop, "stopped", event_session_id, item_uuid, NULL, client_session_id);
}

#endif
