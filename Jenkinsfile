// Builds and deploys the TideDrop relay (image marakusa/tidedrop, VPS port 4890).
// Only the prod branch deploys; other branches just check that the tests pass and the image builds.

pipeline {
    agent any

    environment {
        IMAGE   = 'marakusa/tidedrop'
        TAG     = "${env.BRANCH_NAME == 'prod' ? env.BUILD_NUMBER : 'branch-' + env.BUILD_NUMBER}"
        COMPOSE = 'docker compose -p tidedrop -f deploy/docker-compose.yml'
    }

    options {
        disableConcurrentBuilds()
        buildDiscarder(logRotator(numToKeepStr: '20'))
    }

    stages {
        stage('Test') {
            steps {
                sh 'docker run --rm -v "$PWD":/src -w /src/server node:24-alpine sh -c "npm ci && npm test"'
            }
        }

        stage('Build') {
            steps {
                sh 'docker build -t $IMAGE:$TAG .'
            }
        }

        stage('Deploy') {
            when { branch 'prod' }
            steps {
                // Rolls back to the previous image if the new one isn't healthy within ~60 s.
                sh '''
                    healthy() {
                        for i in $(seq 1 30); do
                            curl -fsS -o /dev/null http://127.0.0.1:4890/api/health && return 0
                            sleep 2
                        done
                        return 1
                    }
                    CID=$($COMPOSE ps -q relay || true)
                    PREV=""
                    if [ -n "$CID" ]; then
                        IMAGE_NOW=$(docker inspect --format '{{.Config.Image}}' "$CID" || true)
                        PREV="${IMAGE_NOW##*:}"
                    fi
                    echo "Currently running: ${PREV:-nothing}"
                    if TIDEDROP_TAG="$TAG" $COMPOSE up -d --remove-orphans && healthy; then
                        docker tag $IMAGE:$TAG $IMAGE:latest
                        echo "Deployed $TAG"
                        exit 0
                    fi
                    $COMPOSE logs --tail=50 relay || true
                    if [ -n "$PREV" ]; then
                        echo "Rolling back to $PREV"
                        TIDEDROP_TAG="$PREV" $COMPOSE up -d && healthy && echo "Rollback is healthy" \
                            || echo "Rollback is NOT healthy either; manual action needed"
                    fi
                    exit 1
                '''
            }
        }
    }

    post {
        always {
            sh '[ "$BRANCH_NAME" = prod ] || docker rmi "$IMAGE:$TAG" || true'
        }
        success {
            // Keep the 5 newest numbered images for rollback.
            sh '''
                docker images "$IMAGE" --format '{{.Tag}}' | grep -E '^[0-9]+$' | sort -n | head -n -5 \
                    | xargs -r -I{} docker rmi "$IMAGE:{}" || true
            '''
        }
    }
}
