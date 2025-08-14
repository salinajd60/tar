## Obtaining Grafana metrics

The `run_locally.sh` script allows each node and loadtester server to write their prometheus metrics on various HTTP ports, allowing them be to scraped and visualized by a locally-running Grafana server. This is extremely helpful in gauging how your deployment is performing at a glance. 

### Setting up Grafana

1. Start Prometheus and Grafana by running:

        $ ./run_prometheus_grafana.sh

    You can check that Prometheus is successfully running by checking http://localhost:9090/graph.


    and you can check that Grafana is successfully running by checking http://localhost:3000/?orgId=1.


2. On visting the URL you would be presented with a login page, the default credentials are username: `admin` and password: `admin` and skip password replacement.

3. From the left navigation bar, add a new Prometheus data source and set the endpoint to be `http://localhost:9090`. Take note of the datasource `uid` in the URL here.

    <p align="center">
        <img src="./resources/prometheus_datasource.png" alt="drawing" width="200"/>
    </p>

4. On the left navigation bar, go to `Dashboard` and import a new dashboard. 

    Then paste in the dashboard JSON as found on the hosted [Somnia Grafana dashboard](https://improbable.grafana.net/d/cdnd6bw4x94hsb/somnia?orgId=1&from=now-15m&to=now&editview=dashboard_json). You should see a dashboard similar to the following, with the datasources currently unlinked:

    <p align="center">
        <img src="./resources/grafana_broken_dashboard.png" alt="drawing" width="200"/>
    </p>

5. Finally, navigate to your dashboard setting and replace all occurences of the remote Prometheus datasource uid `"adndat3uvn85ca"` with the uid you took from step (4). 

    <p align="center">
        <img src="./resources/grafana_local_json.png" alt="drawing" width="200"/>
    </p>

    Once you save the changes, you should see a functioning dashboard:

    <p align="center">
        <img src="./resources/grafana_local_dashboard.png" alt="drawing" width="200"/>
    </p>


    Note that this step is a *one-time setup*. The next time you fire up Grafana locally, this dashboard should automatically become your default landing page.


6. Whenever you want to stop prometheus and grafana, stop the `run_prometheus_grafana.sh` script.
